// AF.1 (docs/plans/AF.md): why each track must stay live — what auto-flatten asks before it lets one sleep. UI thread.
//
//   song   its output is not proven to depend on the song position only: graph::songPosition over the compiled unit from
//          the track's `out` bus, and over the units whose buses reach it (Upstream); what the document and the link add
//          (note chance, a cable into a note device, a lane overridden by hand, a reset that never comes in the loop).
//   use    somebody plays it or reads its inside: armed, monitored, frozen by hand, a cable or sidechain to another
//          track, a watched display tap, its device chain, clip or circuit on screen.
//
// The mixer's params are never "known": a muted track is judged as if it were not. The walk of a unit runs again only
// when its patch or a value it may depend on changed.
#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <map>
#include <unordered_map>
#include <unordered_set>

#include "note_starts.h"
#include "sleep_reasons.h"
#include "pq/app/project_link.h"
#include "pq/graph/song_position.h"
#include "pq/views/view_context.h"

namespace pq::app {

namespace {

constexpr uint32_t kNone = 0xFFFFFFFFu;

StayLive reasonOf(const graph::SongObstacle& o) noexcept {
  using K = graph::SongObstacleKind;
  switch (o.kind) {
    case K::Noise: return o.voice ? StayLive::VoiceNoise : StayLive::Noise;
    case K::FreePhase: return StayLive::FreePhase;
    case K::HeldState: return StayLive::HeldState;
    case K::Feedback: return StayLive::Feedback;
    case K::Plugin: return StayLive::Plugin;
    case K::LiveInput: return StayLive::LiveInput;
    default: return StayLive::Unknown;
  }
}

// Whether the bar phase wraps in every lap of [lo, hi).
bool barStarts(const TimeSigMap& m, Ticks lo, Ticks hi) {
  const int64_t bar = m.ticksToBarBeat(lo).bar;
  const Ticks next = m.barToTicks(bar + 1);
  return next < hi || (m.barToTicks(bar) == lo && next == hi);
}

}  // namespace

std::string_view toText(StayLive s) noexcept {
  static constexpr std::string_view kNames[] = {
      "noise", "noise per voice", "free phase", "held state", "feedback", "plugin", "live input", "not proven",
      "no reset in the loop", "note chance", "modulated note device", "automation overridden", "fed by such a track",
      "frozen by hand", "armed", "monitored", "shares a program with another track", "cable to another track",
      "sidechain to another track", "hears another track by a cable", "a display reads it", "on screen"};
  static_assert(std::size(kNames) == static_cast<size_t>(StayLive::Count));
  return s < StayLive::Count ? kNames[static_cast<size_t>(s)] : std::string_view{};
}

std::string_view whyNever(uint32_t why) noexcept {
  using S = StayLive;
  static constexpr std::pair<S, std::string_view> kWords[] = {  // what the user can most easily do something about first
      {S::Plugin, "it uses a plugin, and a plugin can sound different every time"},
      {S::LiveInput, "it plays a live input"},
      {S::Noise, "it uses noise, which sounds different every time"},
      {S::VoiceNoise, "it uses noise, which sounds different every time"},
      {S::NoteChance, "some of its notes have a chance or a random velocity"},
      {S::FreePhase, "it has an LFO or oscillator that runs freely, so it sounds different every time"},
      {S::NoReset, "it has an LFO or oscillator that no note or bar starts again"},
      {S::HeldState, "one of its devices goes on from what it played before"},
      {S::Feedback, "it has feedback that may never fade out"},
      {S::NoteModulation, "something moves the knobs of its note devices"},
      {S::Upstream, "it gets sound from another track that has to play live"},
      // (Sidechain is any cable into a signal input of another track (lower.h "Sidechains"), Cable one into a knob: the same to the user.)
      {S::Sidechain, "a cable or a sidechain goes from it into another track"},
      {S::Cable, "a cable or a sidechain goes from it into another track"},
      {S::Reads, "a cable or a sidechain from another track goes into it"},
      {S::Merged, "it and another track are wired into one"},
      {S::Unknown, "one of its devices may sound different every time"}};
  for (const auto& [reason, words] : kWords)
    if ((why & kLastingReasons & bit(reason)) != 0) return words;
  return {};
}

struct ProjectLink::AwakeState {
  struct Unit {
    std::shared_ptr<const graph::TypedPatch> typed;
    std::vector<uint32_t> slotOf;                 // per node: its param slot; kNone: none, or a mixer's
    std::vector<uint32_t> values;                 // the params' bits the results were made with (kMoves: a lane)
    std::unordered_map<std::string, graph::SongPosition> of;  // per bus key it writes
    uint64_t used = 0;
  };
  std::unordered_map<const graph::TypedPatch*, Unit> units;
  std::vector<TrackAwake> tracks;
  uint64_t serial = 0, walks = 0;
  std::shared_ptr<const doc::LoweredProject> lowered;  // `tracks` are of: keeps the patches the instances name
};

void ProjectLink::AwakeStateDeleter::operator()(AwakeState* s) const noexcept { delete s; }
ProjectLink::AwakeState* ProjectLink::newAwakeState() { return new AwakeState; }
uint64_t ProjectLink::awakeWalks() const noexcept { return awake_->walks; }

std::span<const ProjectLink::TrackAwake> ProjectLink::readTrackAwake() {
  AwakeState& as = *awake_;
  std::unique_lock lock(compileMutex_, std::try_to_lock);
  if (!lock.owns_lock() || !compiler_ || !lowered_ || !current_ || !deferred_.empty()) return {};
  const doc::Project& p = *current_;
  const graph::ProjectPartition& part = compiler_->partition();
  const graph::ProjectGraph& g = lowered_->graph;
  if (part.unitOf.size() != g.tracks.size() || part.units.size() != compiler_->numUnits()) return {};
  ++as.serial;
  constexpr uint32_t kMoves = 0x7FC0AF01u;  // a NaN no value has

  // ---- the document and the link, per track --------------------------------------------------------------------------
  std::unordered_map<uint32_t, uint32_t> own;  // track id → reasons
  std::unordered_map<uint32_t, const engine::TrackSequenceDesc*> notesOf;
  for (const engine::TrackSequenceDesc& d : seqDescs_)
    if (d.id != 0) notesOf[d.id] = &d;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    uint32_t why = 0;
    if (t.frozen) why |= bit(StayLive::Frozen);
    if (armed(t)) why |= bit(StayLive::Armed);
    if (t.mixer.monitor == doc::MonitorMode::In) why |= bit(StayLive::Monitored);
    if (ctx_ != nullptr && ctx_->anyAutomationOverridden())
      for (const doc::LanePtr& lane : t.lanes)
        if (!lane->points.empty() && ctx_->automationOverridden(lane->param)) why |= bit(StayLive::Override);
    if (const auto it = notesOf.find(t.id.value); it != notesOf.end())
      for (const engine::ClipDesc& c : it->second->clips)
        if (c.active && std::any_of(c.notes.begin(), c.notes.end(),
                                    [](const engine::NoteDesc& n) { return n.enabled && (n.chance < 1.0f || n.velocityRange != 0.0f); }))
          why |= bit(StayLive::NoteChance);
    own[t.id.value] = why;
  });
  auto trackOf = [&](doc::DeviceId d) {
    const doc::Track* t = d.valid() ? doc::findDevice(p, d).track : nullptr;
    return t != nullptr ? t->id.value : 0u;
  };
  auto idOf = [&](uint32_t graphTrack) { return graphTrack < lowered_->trackIds.size() ? lowered_->trackIds[graphTrack].value : 0u; };
  for (const doc::LoweredNoteMod& m : lowered_->noteMods) {  // read a block late: hangs on the block size
    const doc::Wire* w = doc::findWire(p, m.wire);
    const uint32_t to = w != nullptr ? trackOf(w->to) : 0u, from = idOf(m.track);
    own[to != 0 ? to : from] |= bit(StayLive::NoteModulation);
    if (to != from) own[from] |= bit(StayLive::Cable);
  }
  for (const graph::ProjectWire& w : g.wires) {
    // What the mixer puts out is there whether its input is the circuit or a render: no reason to stay live.
    if (w.from.track == w.to.track || w.from.port == "out" || w.from.port == "post" || w.from.port == "pre" || w.from.port == "meter") continue;
    if (idOf(w.from.track) == idOf(w.to.track)) continue;
    own[idOf(w.from.track)] |= bit(w.kind == graph::WireKind::Sidechain ? StayLive::Sidechain : StayLive::Cable);
    own[idOf(w.to.track)] |= bit(StayLive::Reads);
  }
  {
    std::lock_guard slots(mutex_);
    for (const MetaSlot& m : metaSlots_)
      if (m.live && ((m.ring && m.ring->wanted()) || (m.tap && m.tap->wanted())))
        if (const uint32_t t = trackOf(m.device); t != 0) own[t] |= bit(StayLive::Watched);
  }
  std::vector<doc::TrackId> shown;
  if (insideShown_) insideShown_(shown);
  if (ctx_ != nullptr) shown.insert(shown.end(), {ctx_->selectedTrack(), ctx_->detailClip().track, ctx_->liveEditedClip().track});
  for (const doc::TrackId t : shown)
    if (t.valid()) own[t.value] |= bit(StayLive::Shown);

  // ---- the compiled units, bus by bus --------------------------------------------------------------------------------
  constexpr uint32_t kDocumentSong = bit(StayLive::NoteChance) | bit(StayLive::NoteModulation) | bit(StayLive::Override);
  constexpr uint32_t kFedLive = bit(StayLive::Armed) | bit(StayLive::Monitored);
  std::unordered_map<std::string_view, uint32_t> producer;
  for (uint32_t u = 0; u < part.units.size(); ++u)
    for (const std::string& k : compiler_->unit(u).writeKeys) producer.emplace(k, u);
  struct Bus {
    uint32_t why = 0;
    double settle = 0.0;
    bool convolves = false;
  };
  std::unordered_map<std::string, Bus> buses;
  auto ask = [&](auto&& self, const std::string& key) -> Bus {
    if (const auto it = buses.find(key); it != buses.end()) return it->second;
    Bus& b = buses[key];  // (references stay valid while the map grows)
    b.why = bit(StayLive::Unknown);  // stands if the units read each other in a circle
    const auto pit = producer.find(key);
    if (pit == producer.end()) return b;
    const engine::CompiledUnit& cu = compiler_->unit(pit->second);
    if (!cu.typed) return b;
    const graph::Patch& patch = cu.typed->patch;
    AwakeState::Unit& un = as.units[cu.typed.get()];
    if (un.typed != cu.typed) {
      un = {};
      un.typed = cu.typed;
      std::unordered_map<std::string_view, uint32_t> links;
      for (const auto& [name, slot] : cu.links) links.emplace(name, slot);
      un.slotOf.assign(patch.nodeCount(), kNone);
      for (graph::NodeIndex n = 0; n < patch.nodeCount(); ++n) {
        if (patch.node(n).kind != graph::NodeKind::Param) continue;
        const std::string_view name = patch.nodeName(n);
        const std::string_view last = name.substr(std::min(name.size(), name.find("__") == std::string_view::npos ? 0 : name.find("__") + 2));
        // The mixer's own may be anything at the next moment, and must not decide (a mute is not a silence for good).
        if (last == "volume" || last == "pan" || last == "mute" || last == "gate" || last == "sendGate" || last.starts_with("send")) continue;
        if (const auto it = links.find(name); it != links.end()) un.slotOf[n] = it->second;
      }
    }
    if (un.used != as.serial) {
      un.used = as.serial;
      std::vector<uint32_t> values;
      for (const uint32_t s : un.slotOf)
        if (s != kNone)
          values.push_back(s < written_.size() && s < automated_.size() && automated_[s] == 0 && !std::isnan(written_[s])
                               ? std::bit_cast<uint32_t>(written_[s]) : kMoves);
      if (values != un.values) un.of.clear();
      un.values = std::move(values);
    }
    auto it = un.of.find(key);
    if (it == un.of.end()) {
      graph::NodeIndex end = graph::kNone;
      for (const auto& [k, bus] : cu.busNumbers)
        if (bus == key)
          for (graph::NodeIndex n = 0; n < patch.nodeCount(); ++n)
            if (patch.node(n).kind == graph::NodeKind::Output && patch.nodeName(n) == "bus" + std::to_string(k)) end = n;
      if (end == graph::kNone) return b;
      graph::SongPositionOptions o;
      o.sampleRate = cfg_.sampleRate;
      o.param = [&](graph::NodeIndex n) -> std::optional<float> {
        const uint32_t s = un.slotOf[n];
        if (s == kNone || s >= written_.size() || s >= automated_.size() || automated_[s] != 0 || std::isnan(written_[s])) return std::nullopt;
        return written_[s];
      };
      it = un.of.emplace(key, graph::songPosition(*cu.typed, std::span(&end, 1), o)).first;
      ++as.walks;
    }
    const graph::SongPosition& r = it->second;
    Bus out;
    for (const graph::SongObstacle& ob : r.obstacles) out.why |= bit(reasonOf(ob));
    out.settle = r.settle;
    out.convolves = r.convolves;
    const std::vector<uint32_t>& members = part.units[pit->second].tracks;
    for (const uint32_t m : members) out.why |= own[idOf(m)] & kDocumentSong;
    if (r.needsNote || r.needsBar) {
      // The reset must come in every lap — and what sounds must be the notes' own: another signal through a state that
      // waits for its first note would show what the last run left.
      const Ticks lo = loop_.enabled ? loop_.start : 0, hi = loop_.enabled ? loop_.end : std::numeric_limits<Ticks>::max() / 4;
      if (r.needsNote) {
        bool note = !r.clips && r.inputs.empty();
        if (note)
          note = std::any_of(members.begin(), members.end(), [&](uint32_t m) {
            const auto n = notesOf.find(idOf(m));
            return n != notesOf.end() && noteStarts(*n->second, regionWarps_.noteWarp(doc::TrackId{idOf(m)}), lo, hi);
          });
        // (a note device may drop or move what the clips hold)
        for (const uint32_t m : members)
          if (const doc::Track* t = doc::findTrackPtr(p, doc::TrackId{idOf(m)}); t != nullptr)
            for (const doc::DevicePtr& d : t->devices) note = note && !doc::isNoteDevice(*d);
        if (!note) out.why |= bit(StayLive::NoReset);
      }
      if (r.needsBar && loop_.enabled && !barStarts(p.timeline->sigMap, lo, hi)) out.why |= bit(StayLive::NoReset);
    }
    for (const graph::NodeIndex in : r.inputs) {
      uint32_t ordinal = 0;
      for (graph::NodeIndex n = 0; n < in; ++n) ordinal += patch.node(n).kind == graph::NodeKind::Input ? 1u : 0u;
      if (ordinal >= cu.inKeys.size()) {
        out.why |= bit(StayLive::Unknown);
        continue;
      }
      const Bus up = self(self, cu.inKeys[ordinal]);
      uint32_t from = 0;
      const std::string& k = cu.inKeys[ordinal];
      std::from_chars(k.data(), k.data() + k.size(), from);
      if ((up.why & kSongReasons) != 0 || (own[from] & kFedLive) != 0) out.why |= bit(StayLive::Upstream);
      out.settle = std::max(out.settle, up.settle);
      out.convolves |= up.convolves;
    }
    return buses[key] = out;
  };

  as.tracks.clear();
  const size_t count = lowered_->ownTracks != 0 ? lowered_->ownTracks : lowered_->trackIds.size();
  for (size_t i = 0; i < count && i < part.unitOf.size(); ++i) {
    const doc::Track* t = doc::findTrackPtr(p, lowered_->trackIds[i]);
    if (t == nullptr || (t->kind != doc::TrackKind::Midi && t->kind != doc::TrackKind::Audio)) continue;
    const Bus b = ask(ask, std::to_string(t->id.value) + ":out");
    TrackAwake a;
    a.track = t->id;
    a.why = b.why | own[t->id.value];
    if (part.unitOf[i] < part.units.size() && part.units[part.unitOf[i]].merged()) a.why |= bit(StayLive::Merged);
    a.settle = b.settle;
    a.convolves = b.convolves;
    as.tracks.push_back(a);
  }
  as.lowered = lowered_;
  for (auto it = as.units.begin(); it != as.units.end();) it = it->second.used == as.serial ? std::next(it) : as.units.erase(it);
  return as.tracks;
}

std::vector<std::string> ProjectLink::awakeDetails(doc::TrackId track) {
  std::vector<std::string> out;
  std::unique_lock lock(compileMutex_, std::try_to_lock);
  if (!lock.owns_lock() || !lowered_ || awake_->lowered != lowered_ || !current_) return out;
  std::unordered_map<const graph::Patch*, uint32_t> trackOf;
  for (size_t i = 0; i < lowered_->patches.size() && i < lowered_->trackIds.size(); ++i)
    trackOf[&lowered_->patches[i]->patch] = lowered_->trackIds[i].value;
  std::unordered_map<uint64_t, const doc::Device*> deviceOf;  // (track, call node) → device
  doc::forEachDevice(*current_, [&](const doc::Device& d, const doc::Track& t) {
    deviceOf[(uint64_t{t.id.value} << 32) | doc::nodeIdFor(doc::NodeRole::Device, d.id.value, 0)] = &d;
  });
  auto chain = [&](const doc::Device* d) {  // the block and the groups around it
    std::string s;
    for (; d != nullptr; d = d->group.valid() ? doc::findDevice(*current_, d->group).device : nullptr)
      s += (s.empty() ? "" : " in ") + (d->name.empty() ? d->patch : d->name);
    return s;
  };
  const std::string key = std::to_string(track.value) + ":out";
  for (const auto& [ptr, unit] : awake_->units) {
    const auto it = unit.of.find(key);
    if (it == unit.of.end()) continue;
    const graph::TypedPatch& tp = *unit.typed;
    for (const graph::SongObstacle& o : it->second.obstacles) {
      std::string s = std::string(toText(reasonOf(o))) + ": ";
      s += tp.patch.node(o.node).kind == graph::NodeKind::Atom ? graph::atomSignature(tp.patch.node(o.node).atom).name : "a solve block";
      if (o.node < tp.origin.size()) {
        if (const auto t = trackOf.find(tp.origin[o.node].instance < tp.instances.size() ? tp.instances[tp.origin[o.node].instance].patch : nullptr);
            t != trackOf.end() && tp.origin[o.node].node < t->first->nodeCount())  // a block that is the atom itself
          if (const auto d = deviceOf.find((uint64_t{t->second} << 32) | t->first->node(tp.origin[o.node].node).id.value); d != deviceOf.end())
            s += " in " + chain(d->second);
        // Up the instances to the call of a device in a track's patch (a nested expansion's patches may be gone: only
        // their numbers are used).
        for (uint32_t i = tp.origin[o.node].instance; i < tp.instances.size() && i != 0; i = tp.instances[i].parent) {
          const auto t = trackOf.find(tp.instances[tp.instances[i].parent].patch);
          if (t == trackOf.end() || tp.instances[i].callNode >= t->first->nodeCount()) continue;
          if (const auto d = deviceOf.find((uint64_t{t->second} << 32) | t->first->node(tp.instances[i].callNode).id.value); d != deviceOf.end())
            s += " in " + chain(d->second);
          break;
        }
        if (s.find(" in ") == std::string::npos && !tp.patch.nodeName(o.node).empty()) s += " in " + std::string(tp.patch.nodeName(o.node));
      }
      out.push_back(std::move(s));
    }
  }
  return out;
}

}  // namespace pq::app
