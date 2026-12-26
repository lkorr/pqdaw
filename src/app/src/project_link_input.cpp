// T6.4: live input, the link's side (pq/app/project_link.h "Live input").
#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "pq/app/midi_capture.h"
#include "pq/app/project_link.h"
#include "pq/document/edit_clips.h"
#include "pq/document/input_map.h"
#include "pq/document/lower.h"
#include "pq/document/midi_key.h"
#include "pq/document/pitch_resolve.h"
#include "pq/views/computer_keyboard.h"
#include "pq/views/view_context.h"

namespace pq::app {

// KB.1: the views' keyboard sends (equave, step) in the engine table's range.
static_assert(views::ComputerKeyboard::kSteps == engine::kKeyboardSteps);
static_assert(views::ComputerKeyboard::kMinEquave == engine::kKeyboardMinEquave &&
              views::ComputerKeyboard::kMaxEquave == engine::kKeyboardMaxEquave);

namespace {

// A key's pitch as the engine plays it: the NoteDesc fields lowerTrack gives the same drawn note (project_link.cpp),
// which Timeline::setIdentity turns into the note-on's identity fields.
// SM.1: `key` is voice.key (the raw MIDI key, or the computer keyboard's doc::midiKeyOf).
engine::LivePitch livePitch(const doc::InputPitch& ip, const std::vector<doc::TuningId>& signals, int16_t key) {
  engine::LivePitch lp;
  if (!ip.mapped || !(ip.hz > 0.0) || !std::isfinite(static_cast<float>(ip.hz))) return lp;
  lp.id = ip.id;
  lp.hz = static_cast<float>(ip.hz);
  if (ip.follow != doc::PitchFollow::Static) {
    const uint32_t node = doc::tuningNodeIndex(signals, ip.signal);
    if (node != 0) {
      lp.tuning = static_cast<float>(node);
      if (ip.follow == doc::PitchFollow::Degree) {
        lp.degree = static_cast<float>(ip.degree);
        lp.equave = static_cast<float>(ip.equave);
      }
    }
  }
  lp.noteDegree = ip.noteDegree;
  lp.key = key;
  return lp;
}

// Every active MIDI track with its path (as project_link.cpp's forEachMidi: deactivated groups hide their members).
template <class F>
void eachMidi(const std::vector<doc::TrackPtr>& list, doc::TrackPath path, F& f) {
  for (uint32_t i = 0; i < list.size(); ++i) {
    const doc::Track& t = *list[i];
    if (!t.active || path.depth >= doc::kMaxTrackDepth) continue;
    doc::TrackPath here = path;
    here.index[here.depth++] = i;
    if (t.kind == doc::TrackKind::Midi) f(here, t);
    if (t.kind == doc::TrackKind::Group) eachMidi(t.children, here, f);
  }
}

}  // namespace

void ProjectLink::setLivePorts(std::vector<std::string> names, std::vector<float> bendSemitones,
                               std::vector<engine::LiveMpe> mpe, uint32_t tracks, uint32_t remote,
                               uint32_t tell) {  // UI thread
  livePortTracks_ = tracks;
  livePortRemote_ = remote;
  for (uint32_t i = 0; i < engine::kLivePorts; ++i) {
    std::string name = i < names.size() ? std::move(names[i]) : std::string();
    if (name != livePortNames_[i]) ++livePortSerial_[i];  // VP.10: another device: its MPE zones start again
    livePortNames_[i] = std::move(name);
    liveBend_[i] = i < bendSemitones.size() ? bendSemitones[i] : 0.0f;
    liveMpe_[i] = i < mpe.size() ? mpe[i] : engine::LiveMpe::Auto;
    const bool told = std::find(toldPorts_.begin(), toldPorts_.end(), livePortNames_[i]) != toldPorts_.end();
    if (livePortNames_[i].empty() || told) tell &= ~(1u << i);
  }
  tellPorts_.store(tell, std::memory_order_relaxed);
  liveRouteKey_.clear();  // the port indices may mean other ports now
  publishLiveRoutes(*current_, true);
}

uint32_t ProjectLink::livePortsNamed(std::string_view name) const {  // UI thread (AQ.15)
  auto named = [this](std::string_view n) {
    uint32_t bits = 0;
    for (uint32_t i = 0; i < engine::kLivePorts; ++i)
      if (!livePortNames_[i].empty() && livePortNames_[i] == n) bits |= 1u << i;
    return bits;
  };
  if (const uint32_t bits = named(name); bits != 0) return bits;
  const size_t space = name.find_last_of(' ');
  if (space == std::string_view::npos || name.find_first_not_of("0123456789", space + 1) != std::string_view::npos) return 0;
  return named(name.substr(0, space));
}

std::string ProjectLink::describeLiveInput() const {  // UI thread (AQ.15)
  std::string ports;
  for (uint32_t i = 0; i < engine::kLivePorts; ++i) {
    if (livePortNames_[i].empty()) continue;
    const bool notes = (livePortTracks_ >> i) & 1u, controls = (livePortRemote_ >> i) & 1u;
    ports += (ports.empty() ? "" : ", ") + ("\"" + livePortNames_[i] + "\"") +
             (notes && controls ? " (notes, controllers)" : notes ? " (notes)" : " (controllers)");
  }
  std::string s = "- MIDI input: " + (ports.empty() ? std::string("no port open") : ports) + "\n";
  struct Open {
    uint32_t track;
    engine::CapturedNote note;
  };
  std::vector<Open> held;
  std::vector<engine::CapturedNote> notes;
  for (const auto& [id, c] : capture_) {
    if (!c.ring) continue;
    notes.clear();
    const uint64_t written = c.ring->written();
    c.ring->read(written - std::min<uint64_t>(written, c.ring->capacity()), notes);
    for (const engine::CapturedNote& n : notes)
      if (n.endTime == engine::kCaptureOpen) held.push_back({id, n});
  }
  if (held.empty()) return s;
  std::sort(held.begin(), held.end(), [](const Open& a, const Open& b) { return a.note.engineTime < b.note.engineTime; });
  constexpr size_t kMost = 24;
  s += "- live notes held (no note-off yet): " + std::to_string(held.size()) + "\n";
  for (size_t i = 0; i < std::min(held.size(), kMost); ++i) {
    const engine::RawMidi& m = held[i].note.raw;
    const doc::Track* t = current_ ? doc::findTrackPtr(*current_, doc::TrackId{held[i].track}) : nullptr;
    const bool keyboard = m.port == engine::kLiveKeyboard;
    double hz = 0.0;
    if (const auto e = liveCache_.find(held[i].track); e != liveCache_.end())
      if (const auto& keys = keyboard ? e->second.keyboard : e->second.keys; m.d1 < keys.size()) hz = keys[m.d1].hz;
    char b[160];
    std::snprintf(b, sizeof b, " channel %d key %d velocity %d: %.2f Hz, for %.1f s, on track %u", (m.status & 0x0F) + 1, m.d1, m.d2, hz,
                  static_cast<double>(engine_->liveInput().engineNow() - held[i].note.engineTime) / cfg_.sampleRate, held[i].track);
    s += "  - " + (keyboard ? std::string("the computer keyboard") : m.port < engine::kLivePorts ? livePortNames_[m.port] : "?") + b +
         (t != nullptr ? " \"" + t->name + "\"\n" : std::string(" (deleted)\n"));
  }
  if (held.size() > kMost) s += "  - (" + std::to_string(held.size() - kMost) + " more)\n";
  return s;
}

Ticks ProjectLink::liveClipAt() const noexcept {  // UI thread (KB.2): as playhead() reports the transport
  const bool taken = report_.commands >= commandsPosted_;
  const bool playing = taken ? report_.playing || report_.countingIn : optimistic_.playing;
  if (playing) return taken ? report_.tick : optimistic_.tick;
  return ctx_ != nullptr ? ctx_->startMarker() : 0;
}

void ProjectLink::followLiveClips() {  // UI thread (KB.2)
  if (!current_) return;
  const doc::ClipRef e = ctx_ != nullptr ? ctx_->liveEditedClip() : doc::ClipRef{};
  const Ticks at = liveClipAt();
  if (e.track == liveEdited_.track && e.clip == liveEdited_.clip && at >= liveFrom_ && at < liveTo_) return;
  publishLiveRoutes(*current_, false);
}

void ProjectLink::publishLiveRoutes(const doc::Project& p, bool force) {  // UI thread
  // KB.2: each track's live clip, from the clip view's clip and the playhead / start marker.
  const doc::ClipRef edited = ctx_ != nullptr ? ctx_->liveEditedClip() : doc::ClipRef{};
  const Ticks at = liveClipAt();
  Ticks spanFrom = std::numeric_limits<Ticks>::min(), spanTo = std::numeric_limits<Ticks>::max();
  engine::LiveRouteDesc desc;
  std::vector<uint64_t> key;
  std::unordered_map<uint32_t, LiveCacheEntry> next;
  auto visit = [&](const doc::TrackPath& path, const doc::Track& t) {
    const doc::Mixer& m = t.mixer;
    const bool listens = m.monitor == doc::MonitorMode::In || (m.monitor == doc::MonitorMode::Auto && armed(t));
    if (!listens || m.midiIn.kind == doc::MidiInputKind::None) return;
    uint32_t sources = 0;
    if (m.midiIn.kind == doc::MidiInputKind::All) {
      sources = 1u << engine::kLiveKeyboard;
      for (uint32_t i = 0; i < engine::kLivePorts; ++i)
        if (!livePortNames_[i].empty()) sources |= livePortTracks_ & (1u << i);
    } else if (m.midiIn.port == doc::kComputerKeyboardPort) {
      sources = 1u << engine::kLiveKeyboard;
    } else {
      sources = livePortsNamed(m.midiIn.port) & livePortTracks_;
    }
    if (sources == 0) return;  // its port is not open
    const uint32_t slot = slotForTrack(t.id);
    if (slot == kNoSlot) return;
    // The tables: cached on the definition its live clip's notes resolve in (KB.2), its node table and its note input.
    const doc::LiveClip live = doc::liveClip(t, edited.track == t.id ? edited.clip : doc::ClipId{}, at);
    spanFrom = std::max(spanFrom, live.from);
    spanTo = std::min(spanTo, live.to);
    const doc::EffectiveTuning eff = doc::effectiveTuningRef(p, path, live.clip);
    if (eff.def == nullptr) return;
    EntryPtr table;
    if (eff.main.valid() && doc::hasTuningSignal(*eff.def)) {
      std::lock_guard lock(mutex_);
      if (const EntryPtr* e = tuningEntry(eff.main, *eff.def); e != nullptr && (*e)->built) table = *e;
    }
    std::vector<doc::TuningId> signals = doc::trackTuningSignals(p, path);
    LiveCacheEntry entry;
    auto it = liveCache_.find(t.id.value);
    if (it != liveCache_.end() && it->second.def == eff.def && it->second.table == table.get() &&
        it->second.input == t.noteInput && it->second.signals == signals) {
      entry = std::move(it->second);
    } else {
      std::shared_ptr<const tuning::Tuning> play;
      if (table) play = std::shared_ptr<const tuning::Tuning>(table, &*table->built);  // held by the entry
      auto map = doc::buildInputPitchMap(p, t.id, t.noteInput, std::move(play), live.clip);
      if (!map.ok()) return;
      const doc::InputPitchMap& im = **map;
      entry.def = eff.def;
      entry.table = table.get();
      entry.input = t.noteInput;
      entry.signals = signals;
      entry.from = current_;
      entry.held = table;
      entry.keys.reserve(doc::InputPitchMap::kKeys);
      for (uint32_t k = 0; k < doc::InputPitchMap::kKeys; ++k)
        entry.keys.push_back(livePitch(im.at(static_cast<uint8_t>(k)), signals, static_cast<int16_t>(k)));
      // The computer keyboard: degrees 0 … 35 above each equave offset (KB.1) (a 12-TET key map counts semitones from key 60).
      const bool twelve = t.noteInput.keyMap == doc::InputKeyMap::TwelveTetNearest ||
                          t.noteInput.keyMap == doc::InputKeyMap::TwelveTetHz;
      const int64_t size = twelve ? 12 : std::max<int64_t>(im.degreesPerEquave(), 1);
      entry.keyboard.reserve(engine::kKeyboardKeys);
      // SM.1: a keyboard key's voice.key is a drawn note's (doc::midiKeyOf of what it plays); with a 12-TET key map
      // the key it stands for (60 + d).
      const doc::DegreeKeyMap degreeKeys(eff.def);
      for (uint32_t i = 0; i < engine::kKeyboardKeys; ++i) {
        const auto k = static_cast<uint8_t>(i);
        const int64_t d = int64_t{engine::keyboardEquave(k)} * size + engine::keyboardStep(k);
        const doc::InputPitch ip = im.pitchForDegree(d);
        const std::optional<double> kd =
            std::isnan(ip.noteDegree) ? std::nullopt : std::optional<double>(static_cast<double>(ip.noteDegree));
        const int16_t mk = twelve ? tuning::midiKeyOrNone(60 + d) : doc::midiKeyOf(ip.id, kd, ip.hz, degreeKeys);
        entry.keyboard.push_back(livePitch(ip, signals, mk));
      }
    }
    entry.sources = sources;  // TU.2b: drainMidiNotes routes as this image does
    entry.channel = m.midiIn.channel;
    engine::LiveTrackDesc td;
    td.slot = slot;
    td.hzMode = t.noteInput.mode == doc::NoteInputMode::Hz;
    td.sources = sources;
    td.channel = m.midiIn.channel;
    td.keys = entry.keys;
    td.keyboard = entry.keyboard;
    // T6.9: Capture MIDI's ring, allocated the first time the track listens (here, off the audio thread).
    CaptureState& cs = capture_[t.id.value];
    if (!cs.ring) cs.ring = std::make_shared<engine::CaptureRing>(engine::kCaptureNotes);
    td.capture = cs.ring;
    desc.tracks.push_back(std::move(td));
    key.insert(key.end(), {t.id.value, slot, sources, m.midiIn.channel, reinterpret_cast<uintptr_t>(entry.def),
                           reinterpret_cast<uintptr_t>(entry.table), static_cast<uint64_t>(t.noteInput.mode),
                           static_cast<uint64_t>(t.noteInput.keyMap), signals.size(),
                           reinterpret_cast<uintptr_t>(cs.ring.get())});
    for (const doc::TuningId s : signals) key.push_back(s.value);
    next.emplace(t.id.value, std::move(entry));
  };
  eachMidi(p.tracks, doc::TrackPath{}, visit);
  // T6.9: a deleted track's ring goes (the engine lets go of it once the image without it is current).
  std::erase_if(capture_, [&](const auto& kv) { return doc::findTrackPtr(p, doc::TrackId{kv.first}) == nullptr; });
  for (uint32_t i = 0; i < engine::kLiveSources; ++i) {
    desc.bendSemitones[i] = liveBend_[i];
    desc.mpe[i] = liveMpe_[i];
    desc.portSerial[i] = livePortSerial_[i];
    key.push_back(static_cast<uint64_t>(std::lround(liveBend_[i] * 1000.0f)));
    key.push_back((static_cast<uint64_t>(livePortSerial_[i]) << 8) | static_cast<uint64_t>(liveMpe_[i]));
  }
  liveCache_ = std::move(next);
  liveEdited_ = edited;
  liveFrom_ = spanFrom;
  liveTo_ = spanTo;
  // VP.9: the control mappings (their slots, curves and sources may change without any route changing).
  controlDescs(p, desc.controls);
  auto same = [](const engine::LiveControlDesc& a, const engine::LiveControlDesc& b) {
    return a.sources == b.sources && a.channel == b.channel && a.kind == b.kind && a.number == b.number &&
           a.param == b.param && a.min == b.min && a.max == b.max && a.takeover == b.takeover && a.encoding == b.encoding &&
           a.curved == b.curved &&
           (!a.curved || a.curve == b.curve) && a.tag == b.tag && a.state == b.state;
  };
  const bool controlsSame = std::equal(desc.controls.begin(), desc.controls.end(), publishedControls_.begin(),
                                       publishedControls_.end(), same);
  if (!force && controlsSame && key == liveRouteKey_ && liveEngine_ == engine_.get()) {
    syncControlPositions(p);
    return;
  }
  auto img = engine::LiveRouteImage::build(desc);
  if (!img.ok()) {
    setError("live input: " + img.error().message);
    return;
  }
  engine_->liveInput().publish(std::move(img.value()));
  engine_->liveInput().collect(engine_->audioStopped());
  liveRouteKey_ = std::move(key);
  liveEngine_ = engine_.get();
  liveTracks_ = static_cast<uint32_t>(desc.tracks.size());
  ++livePublishes_;
  publishedControls_ = std::move(desc.controls);
  controlsMapped_.store(!publishedControls_.empty(), std::memory_order_release);
  syncControlPositions(p);
}

// ---- VP.9: control mappings ------------------------------------------------------------------------------------

namespace {
double controlNow() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
}  // namespace

// MM.1: where a mapping's position lives. A device param: its knob position (the patch's declaration), its slot the
// driven control's position or its value through the control's curve. Any other param: its position on its automation
// lane (views::paramDisplay — the fader, a log frequency, a generator across its MOS and sister), its slot (if the
// lowering has one: lower.h paramKey) holding the value in units through a curve sampled from that law; a param with
// no slot (a groove's: the warp compile samples the document) moves through the document alone (pollControls).
// nullopt: the target cannot be mapped now (its device's patch lacks the param, its owner is gone).
std::optional<ProjectLink::ControlTarget> ProjectLink::controlTarget(const doc::Project& p, const doc::ControlMapping& m) const {
  ControlTarget t;
  if (m.target.kind == doc::ParamKind::DeviceParam) {
    const doc::Device* d = doc::findDevice(p, doc::DeviceId{m.target.owner}).device;
    const graph::Patch* callee = d != nullptr ? devices_->patchOf(*d) : nullptr;
    if (callee == nullptr) return std::nullopt;
    const graph::ParamDecl* decl = nullptr;
    for (graph::NodeIndex v = 0; v < callee->nodeCount() && decl == nullptr; ++v)
      if (callee->node(v).kind == graph::NodeKind::Param && callee->nodeName(v) == m.param) decl = &callee->paramDecl(v);
    if (decl == nullptr) return std::nullopt;  // the patch has no such param (now)
    t.position = static_cast<float>(doc::paramPosition(*d, m.param, *decl));
    const std::string key = "dev" + std::to_string(m.target.owner) + ":" + m.param;
    if (drivenKeys_.count(key) != 0) {
      t.slot = paramSlot(key + std::string(doc::kPositionKeySuffix));
    } else {
      t.slot = paramSlot(key);
      t.curved = true;
      t.curve = doc::controlCurve(*d, m.param, *decl);
    }
    return t;
  }
  if (!doc::paramTargetExists(p, m.target)) return std::nullopt;
  t.display = views::paramDisplay(p, m.target);
  t.position = static_cast<float>(views::displayNorm(t.display, views::currentParamValue(p, m.target, devices_.get())));
  const std::string key = doc::paramKey(m.target);
  t.slot = key.empty() ? kNoSlot : paramSlot(key);
  t.curved = true;
  // The lane's law as a curve of 16 linear pieces (exact for a linear law; a fader / log law within a piece's chord).
  const double lo = views::displayValue(t.display, 0.0), hi = views::displayValue(t.display, 1.0);
  dsp::Curve c = dsp::curvePreset(dsp::CurvePreset::Linear, lo, hi);
  if (hi != lo && t.display.scale != views::ParamDisplay::Scale::Linear) {
    c.preset = dsp::CurvePreset::Custom;
    c.segments = dsp::kMaxCurveSegments;
    for (uint32_t i = 0; i <= dsp::kMaxCurveSegments; ++i) {
      const double u = static_cast<double>(i) / dsp::kMaxCurveSegments;
      c.points[i] = {u, std::clamp((views::displayValue(t.display, u) - lo) / (hi - lo), 0.0, 1.0)};
    }
    for (uint32_t i = 0; i < dsp::kMaxCurveSegments; ++i) c.shapes[i] = {};
  }
  if (m.target.kind == doc::ParamKind::TrackMute) c.step = 1.0;  // the activator: on or off
  t.curve = c;
  return t;
}

// Each mapping whose target can play (controlTarget): its slot, its sources (by port name; "": every open port), its
// shared state — VP.13b (L12): kept per MAPPING (its target, param and controller), so two mappings never mix Pickup /
// Scale state and a remapped controller starts afresh.
void ProjectLink::controlDescs(const doc::Project& p, std::vector<engine::LiveControlDesc>& out) {
  out.clear();
  // BR21.F (ticket 2026-12-21_08-29-01): what each mapping's controller last wrote survives the rebuild. Every tuning
  // param write republishes the routes (a region hint moved with the generator needs a new table), and a rebuilt entry
  // that forgot it took the controller's own move for a move "elsewhere" (syncControlPositions): Pickup re-armed at a
  // document position the audio thread had already passed — the knob locked after a few percent, near equalized at
  // every crossing.
  struct Followed {
    float lastSeen, followed;
    double value;
  };
  std::map<uint32_t, Followed> followed;
  for (const ControlEntry& e : controls_) followed[e.tag] = {e.lastSeen, e.followed, e.followedValue};
  controls_.clear();
  std::map<std::string, std::pair<uint32_t, std::shared_ptr<engine::ControlState>>> states;
  for (const doc::ControlMapping& m : doc::controlMappingsOf(p)) {
    const std::optional<ControlTarget> target = controlTarget(p, m);
    if (!target) continue;
    uint32_t sources = m.port.empty() ? 0u : livePortsNamed(m.port);
    if (m.port.empty())
      for (uint32_t i = 0; i < engine::kLivePorts; ++i)
        if (!livePortNames_[i].empty()) sources |= 1u << i;
    sources &= livePortRemote_;
    const std::string id = std::to_string(static_cast<int>(m.target.kind)) + ":" + std::to_string(m.target.owner) + ":" +
                           std::to_string(m.target.target) + ":" + m.param + "|" + m.port + "|" + std::to_string(m.channel) +
                           ":" + std::to_string(static_cast<int>(m.source)) + ":" + std::to_string(m.number);
    auto it = controlStates_.find(id);
    std::pair<uint32_t, std::shared_ptr<engine::ControlState>> st;
    if (it != controlStates_.end()) {
      st = it->second;
    } else {
      st = {nextControlTag_++, std::make_shared<engine::ControlState>()};
      st.second->external.store(target->position, std::memory_order_relaxed);
      st.second->gen.store(1, std::memory_order_release);
    }
    states[id] = st;
    engine::LiveControlDesc c;
    c.sources = sources;
    c.channel = m.channel;
    c.kind = static_cast<engine::ControlSource>(m.source);
    c.number = m.number;
    c.min = static_cast<float>(m.min);
    c.max = static_cast<float>(m.max);
    c.takeover = static_cast<engine::ControlTakeover>(m.takeover);
    c.encoding = static_cast<engine::ControlEncoding>(m.encoding);  // MM.1
    c.tag = st.first;
    c.state = st.second;
    c.param = target->slot;
    c.curved = target->curved;
    c.curve = target->curve;
    ControlEntry e;
    e.target = m.target;
    e.param = m.param;
    e.display = target->display;
    e.slot = c.param;
    e.tag = c.tag;
    e.state = c.state;
    if (const auto f = followed.find(e.tag); f != followed.end()) {  // BR21.F: the same mapping (its state kept)
      e.lastSeen = f->second.lastSeen;
      e.followed = f->second.followed;
      e.followedValue = f->second.value;
    }
    controls_.push_back(std::move(e));
    if (sources != 0) out.push_back(std::move(c));
  }
  controlStates_ = std::move(states);
}

void ProjectLink::syncControlPositions(const doc::Project& p) {  // UI thread
  for (ControlEntry& e : controls_) {
    float pos = 0.0f;
    double value = 0.0;
    if (e.target.kind == doc::ParamKind::DeviceParam) {
      const doc::Device* d = doc::findDevice(p, doc::DeviceId{e.target.owner}).device;
      const graph::Patch* callee = d != nullptr ? devices_->patchOf(*d) : nullptr;
      if (callee == nullptr) continue;
      graph::NodeIndex v = 0;
      while (v < callee->nodeCount() && (callee->node(v).kind != graph::NodeKind::Param || callee->nodeName(v) != e.param)) ++v;
      if (v == callee->nodeCount()) continue;
      pos = static_cast<float>(doc::paramPosition(*d, e.param, callee->paramDecl(v)));
      value = pos;
    } else {  // MM.1: its position on its lane's law
      if (!doc::paramTargetExists(p, e.target)) continue;
      value = views::currentParamValue(p, e.target, devices_.get());
      pos = static_cast<float>(views::displayNorm(e.display, value));
    }
    if (pos == e.lastSeen) continue;
    e.lastSeen = pos;
    // Moved by something else than the controller: takeover starts again from there. (MM.1: a param the document
    // keeps in units comes back through its law, so the controller's own move is compared within a hair. BR21.F: in
    // value — the law may have moved with it — within a hair of its span.)
    const double hair = e.target.kind == doc::ParamKind::DeviceParam
                            ? 1e-4
                            : 1e-4 * std::max(1e-9, std::fabs(views::displayValue(e.display, 1.0) - views::displayValue(e.display, 0.0)));
    if (!std::isnan(e.followedValue) && std::fabs(value - e.followedValue) <= hair) {
      e.followed = pos;  // the controller's own move, as the (possibly new) law shows it
      continue;
    }
    if (std::fabs(pos - e.followed) > 1e-4f || std::isnan(e.followed)) {
      e.state->external.store(pos, std::memory_order_relaxed);
      e.state->gen.fetch_add(1, std::memory_order_release);
      ++controlRearms_;
    }
  }
}

void ProjectLink::setMidiLearn(bool on) {  // UI thread
  if (on && !midiFeedOn_.load(std::memory_order_relaxed)) {
    discardMidiNotes();
    midiFeedIdle_.store(true, std::memory_order_seq_cst);
  }
  midiLearn_.store(on, std::memory_order_release);
}

bool ProjectLink::pollControls() {  // UI thread
  if (!engine_) return false;
  doc::DocumentStore* store = ctx_ != nullptr ? &ctx_->store() : recordStore_;
  std::vector<engine::ControlFeedback> latest;
  engine::ControlFeedback fb;
  while (engine_->liveInput().popControl(fb)) {
    auto it = std::find_if(latest.begin(), latest.end(), [&](const engine::ControlFeedback& x) { return x.tag == fb.tag; });
    if (it != latest.end()) *it = fb;
    else latest.push_back(fb);
  }
  if (latest.empty() || store == nullptr) return false;
  const double now = controlNow();
  if (now - controlLastFollow_ > kControlGestureGap) ++controlGesture_;  // a new controller gesture: a new undo step
  controlLastFollow_ = now;
  bool changed = false;
  for (const engine::ControlFeedback& f : latest) {
    auto e = std::find_if(controls_.begin(), controls_.end(), [&](const ControlEntry& x) { return x.tag == f.tag; });
    if (e == controls_.end()) continue;  // a mapping removed since
    if (e->slot != kNoSlot) {  // the engine has the value already: the document's write of it is skipped
      coverSlot(e->slot);
      written_[e->slot] = f.value;
      // VS.49: (the audio thread knows the slot of the routes it has alone: the newest one, or, for what it wrote just before an edit moved the
      // param on, the one before)
      if (followSlot(e->slot, f.value) && !engine_->setParam(e->slot, f.value)) written_[e->slot] = std::numeric_limits<float>::quiet_NaN();
    }
    e->followed = f.position;
    e->lastSeen = f.position;
    // MM.1: a device param takes its knob position; any other param its value on its lane's law.
    const double value = e->target.kind == doc::ParamKind::DeviceParam ? static_cast<double>(f.position)
                                                                       : views::displayValue(e->display, f.position);
    e->followedValue = value;  // BR21.F
    const std::optional<doc::Command> cmd = doc::ops::paramValueCommand(*store->current(), e->target, e->param, value);
    const bool took = cmd && store->dispatchCoalescing(*cmd, 0x5650390000000000ull | controlGesture_).ok();
    if (!took) paramsTold_ = false;  // VS.27: (the engine has what the document has not: the next change writes them all)
    changed |= took;
  }
  return changed;
}

void ProjectLink::setAutoArm(uint32_t trackId) {  // UI thread (KB.1)
  if (trackId == autoArm_) return;
  autoArm_ = trackId;
  if (current_) publishLiveRoutes(*current_, false);  // the route key changes when the listening set does
}

bool ProjectLink::armed(const doc::Track& t) const noexcept {
  if (t.frozen) return false;  // FZ.3: its instrument is not lowered, so the notes would reach nothing
  return t.mixer.arm || (autoArm_ != 0 && t.id.value == autoArm_ && t.kind == doc::TrackKind::Midi);
}

void ProjectLink::liveKey(int32_t equave, int32_t step, float velocity, bool on) {  // UI thread
  if (step < 0 || step >= engine::kKeyboardSteps) return;
  equave = std::clamp(equave, engine::kKeyboardMinEquave, engine::kKeyboardMaxEquave);
  engine::RawMidi m;
  m.stamp = static_cast<int64_t>(engine::qpcNow100ns());
  m.port = static_cast<uint8_t>(engine::kLiveKeyboard);
  m.status = on ? 0x90 : 0x80;
  m.d1 = engine::keyboardKey(equave, step);
  m.d2 = static_cast<uint8_t>(std::clamp(std::lround(velocity), on ? 1l : 0l, 127l));
  (void)livePorts_->push(engine::kLiveKeyboard, m);  // a full ring releases the keyboard's notes (no stuck note)
  engine_->wake();  // a sleeping engine runs the next block (and restarts a suspended stream)
}

// ---- TU.2b: the UI's MIDI-in note feed ----------------------------------------------------------------------------

void ProjectLink::feedMidiNote(uint32_t port, const engine::RawMidi& m) noexcept {  // RT-safe: the port's thread
  const bool notes = midiFeedOn_.load(std::memory_order_acquire);
  // VP.9: controller messages too while MIDI Map mode learns or a mapping is routed (the drain follows the engine's
  // applied positions into the document).
  const bool controls = midiLearn_.load(std::memory_order_acquire) || controlsMapped_.load(std::memory_order_acquire);
  const uint8_t kind = m.status & 0xF0;
  const bool on = kind == 0x90 && m.d2 != 0;
  // AQ.15: a note that reaches no track, for the status line (seq_cst: as the feed's messages below).
  bool tell = false;
  if (on && ((tellPorts_.load(std::memory_order_relaxed) >> port) & 1u) != 0) {
    uint32_t none = 0;
    tell = unplayedNote_.compare_exchange_strong(none, 0x80000000u | port << 16 | (m.status & 0x0Fu) << 8 | m.d1,
                                                 std::memory_order_seq_cst);
  }
  const bool note = kind == 0x80 || kind == 0x90 || (kind == 0xB0 && (m.d1 == 120 || m.d1 == 123));
  const bool control = kind == 0xB0 || kind == 0xD0 || kind == 0xE0 || on;
  const bool feed = (notes && note) || (controls && control);
  if (feed) (void)midiFeed_->push(port, m);  // full: counted; the drain then drops this port's held notes
  if (!feed && !tell) return;
  // seq_cst with drainMidiNotes' store: a message pushed after a drain began is either drained by it or notifies.
  if (!midiFeedIdle_.load(std::memory_order_seq_cst) || !midiFeedIdle_.exchange(false, std::memory_order_seq_cst)) return;
  if (auto fn = midiNotify_.load(std::memory_order_acquire)) fn(midiNotifyUser_.load(std::memory_order_relaxed));
}

void ProjectLink::discardMidiNotes() noexcept {  // UI thread
  engine::RawMidi m;
  for (uint32_t p = 0; p < engine::kLivePorts; ++p) {
    while (midiFeed_->ring(p).tryPop(m)) {
    }
    midiOverflow_[p] = midiFeed_->overflows(p);
  }
}

void ProjectLink::listenMidiNotes(bool on) {  // UI thread
  midiListeners_ = std::max(0, midiListeners_ + (on ? 1 : -1));
  const bool want = midiListeners_ > 0;
  if (want == midiFeedOn_.load(std::memory_order_relaxed)) return;
  if (want) {
    discardMidiNotes();  // nothing from before
    midiFeedIdle_.store(true, std::memory_order_seq_cst);
    midiFeedOn_.store(true, std::memory_order_release);
  } else {
    midiFeedOn_.store(false, std::memory_order_release);
    discardMidiNotes();
    midiHeld_.clear();  // nobody listens: no notification
  }
}

void ProjectLink::tellUnplayedNote(uint32_t note) {  // UI thread (AQ.15)
  const uint32_t port = (note >> 16) & 0xFFu, channel = (note >> 8) & 0x0Fu, key = note & 0x7Fu;
  if (ctx_ == nullptr || port >= engine::kLivePorts || ((tellPorts_.load(std::memory_order_relaxed) >> port) & 1u) == 0) return;
  for (const engine::LiveControlDesc& c : publishedControls_)
    if (((c.sources >> port) & 1u) != 0 && (c.channel == 0 || c.channel == channel + 1) &&
        c.kind == engine::ControlSource::NoteVelocity && c.number == key)
      return;  // a pad that is mapped did its work
  tellPorts_.fetch_and(~(1u << port), std::memory_order_relaxed);
  toldPorts_.push_back(livePortNames_[port]);
  ctx_->setStatus("\"" + livePortNames_[port] + "\" sent a note that no track plays: \"Track\" is off for this port (Preferences > MIDI)");
}

void ProjectLink::drainMidiNotes() {  // UI thread
  midiFeedIdle_.store(true, std::memory_order_seq_cst);
  const bool learning = midiLearn_.load(std::memory_order_relaxed);  // (a learn ends it)
  bool changed = false;
  bool controlMsg = false;
  engine::RawMidi m;
  for (uint32_t p = 0; p < engine::kLivePorts; ++p) {
    if (const uint64_t o = midiFeed_->overflows(p); o != midiOverflow_[p]) {  // lost messages: no stuck lit note
      midiOverflow_[p] = o;
      changed |= std::erase_if(midiHeld_, [p](const views::LiveMidiNote& n) { return n.port == p; }) != 0;
    }
    while (midiFeed_->ring(p).tryPop(m)) {
      const uint8_t kind = m.status & 0xF0;
      if (kind == 0xB0 || kind == 0xD0 || kind == 0xE0 || (kind == 0x90 && m.d2 != 0)) {  // VP.9
        controlMsg = true;
        // CC 120 / 121 / 123 (sound off, reset, notes off) are channel messages, never a learned control.
        const bool channelMode = kind == 0xB0 && (m.d1 == 120 || m.d1 == 121 || m.d1 == 123);
        const bool remote = (livePortRemote_ >> p) & 1u;  // AQ.15
        if (midiLearn_.load(std::memory_order_relaxed) && ctx_ != nullptr && !channelMode && remote) {
          views::ViewContext::LearnedControl lc;
          lc.port = livePortNames_[p];
          lc.channel = static_cast<uint8_t>((m.status & 0x0F) + 1);
          lc.source = kind == 0xB0   ? doc::ControlSourceKind::Cc
                      : kind == 0xD0 ? doc::ControlSourceKind::ChannelPressure
                      : kind == 0xE0 ? doc::ControlSourceKind::PitchBend
                                     : doc::ControlSourceKind::NoteVelocity;
          lc.number = kind == 0xB0 || kind == 0x90 ? static_cast<uint8_t>(m.d1 & 0x7F) : 0;
          lc.value = static_cast<uint8_t>(m.d2 & 0x7F);  // MM.1: a relative encoder is told by its values
          (void)ctx_->midiLearned(lc);
        }
      }
      if (midiFeedOn_.load(std::memory_order_relaxed)) changed |= routeMidiNote(m);
    }
  }
  if (changed && ctx_ != nullptr) ctx_->liveMidiNotesChanged();
  if (const uint32_t n = unplayedNote_.exchange(0, std::memory_order_seq_cst); n != 0 && !learning) tellUnplayedNote(n);
  // VP.9: follow what the mappings applied; the engine may not have taken the last messages yet: look again shortly,
  // until the controller has been still for a while.
  const double now = controlNow();
  if (controlMsg) controlLastMsg_ = now;
  if (!controls_.empty()) (void)pollControls();
  if (!controls_.empty() && now - controlLastMsg_ < 0.3 && controlTimer_ && now >= controlTimerDue_) {
    controlTimerDue_ = now + 0.02;  // one timer in flight
    controlTimer_(0.02);
  }
}

bool ProjectLink::routeMidiNote(const engine::RawMidi& m) {  // UI thread
  const uint8_t kind = m.status & 0xF0, ch = m.status & 0x0F, port = m.port, key = m.d1 & 0x7F;
  if (kind == 0xB0) {  // All Notes Off / All Sound Off: the channel's notes
    return std::erase_if(midiHeld_, [&](const views::LiveMidiNote& n) { return n.port == port && n.channel == ch; }) != 0;
  }
  // A note-on of a held key restarts it; a note-off ends it on every track.
  bool changed = std::erase_if(midiHeld_, [&](const views::LiveMidiNote& n) {
                   return n.port == port && n.channel == ch && n.key == key;
                 }) != 0;
  if (kind != 0x90 || m.d2 == 0) return changed;
  for (const auto& [id, e] : liveCache_) {
    if (port >= engine::kLivePorts || !((e.sources >> port) & 1u)) continue;
    if (e.channel != 0 && e.channel != ch + 1) continue;
    if (key >= e.keys.size()) continue;
    const engine::LivePitch& lp = e.keys[key];
    if (!lp.mapped()) continue;  // the key plays nothing there
    midiHeld_.push_back({id, port, ch, key, lp.noteDegree, lp.hz});
    changed = true;
  }
  return changed;
}

// ---- T6.9: Capture MIDI ------------------------------------------------------------------------------------------

const engine::CaptureRing* ProjectLink::captureRing(doc::TrackId id) const {  // UI thread
  const auto it = capture_.find(id.value);
  return it == capture_.end() ? nullptr : it->second.ring.get();
}

void ProjectLink::panic() {  // UI thread (M6 review L16)
  if (engine_) engine_->panic();
}

bool ProjectLink::captureMidi(Ticks insertMarker) {  // UI thread
  doc::DocumentStore* store = ctx_ != nullptr ? &ctx_->store() : recordStore_;
  if (store == nullptr) return false;
  const views::PlayheadSnapshot ph = playhead();  // first: it may commit a recording session (a new snapshot)
  const bool playing = ph.playing && !ph.countingIn;
  const doc::Snapshot snap = store->current();
  const doc::Project& p = *snap;
  // The listening tracks (those the routes have a table for), each from its last capture on.
  struct Read {
    uint32_t id;
    uint64_t written;
    std::vector<engine::CapturedNote> notes;
    std::vector<engine::CapturedPoint> points;  // VP.10b
    uint64_t lostBefore = 0;                    // VP.13b (L17)
  };
  std::vector<Read> reads;
  for (const auto& [id, entry] : liveCache_) {
    const auto it = capture_.find(id);
    const doc::Track* t = doc::findTrackPtr(p, doc::TrackId{id});
    if (it == capture_.end() || !it->second.ring || t == nullptr) continue;
    Read r{id, it->second.ring->written(), {}, {}, it->second.ring->pointsLostBefore()};
    it->second.ring->read(it->second.mark, r.notes);
    if (r.notes.empty()) continue;
    it->second.ring->readPoints(r.notes.front().seq, r.points);
    reads.push_back(std::move(r));
  }
  std::sort(reads.begin(), reads.end(), [](const Read& a, const Read& b) { return a.id < b.id; });  // a stable order
  std::vector<CaptureTrack> tracks;
  for (const Read& r : reads) tracks.push_back({doc::TrackId{r.id}, r.notes, r.points, r.lostBefore});
  CaptureTiming timing;
  timing.sampleRate = cfg_.sampleRate;
  timing.now = engine_->liveInput().engineNow();
  timing.noteBack = int64_t{engine_->liveInput().latency()} + engine_->recorder().outputLatency();
  timing.pdc = outputLatency();
  timing.playing = playing;
  timing.insertMarker = insertMarker;
  timing.rampFrames = engine_->liveInput().bendRampFrames();  // VP.10b
  timing.loop = loopSent_ && loop_.enabled;
  timing.loopStart = loop_.start;
  timing.loopEnd = loop_.end;
  const CapturePlan plan = planCapture(p, tracks, timing);
  if (plan.clips.empty()) return false;
  auto e = doc::ops::captureClip(p, store->ids(), plan.clips, plan.bpm);
  if (!e.ok()) {
    setError("capture: " + e.error().message);
    return false;
  }
  if (Status st = store->dispatch(e->command); !st.ok()) {
    setError("capture: " + st.error().message);
    return false;
  }
  for (const Read& r : reads) capture_[r.id].mark = r.written;  // "since the last capture"
  captureNote_ = plan.note;  // BR.AN
  if (plan.curvesLost != 0)  // VP.13b (L17): the clip is there; say what it may lack
    setError("capture: " + std::to_string(plan.curvesLost) +
             " older notes may lack their bends / pressure / timbre (the capture's movement history was full)");
  return true;
}

}  // namespace pq::app
