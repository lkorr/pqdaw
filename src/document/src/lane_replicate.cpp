// SL.3: replicated groups (lane_replicate.h).
#include "lane_replicate.h"

#include <algorithm>
#include <array>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "pq/document/model.h"
#include "pq/graph/atoms.h"
#include "pq/meta/registry.h"
#include "pq/meta/type.h"

namespace pq::doc {

uint32_t LaneReplicas::anchorOf(uint32_t helperWire) const noexcept {
  const auto it = std::lower_bound(helperWires.begin(), helperWires.end(), helperWire,
                                   [](const Anchor& a, uint32_t id) { return a.id < id; });
  return it != helperWires.end() && it->id == helperWire ? it->anchor : 0u;
}

uint32_t LaneReplicas::lanes(uint32_t id) const noexcept {
  const uint32_t o = original(id);
  const auto it = std::lower_bound(members.begin(), members.end(), o, [](const auto& m, uint32_t x) { return m.first < x; });
  return it != members.end() && it->first == o ? it->second : 0u;
}

uint32_t LaneReplicas::analysedLanes(uint32_t id) const noexcept {
  const auto it = std::lower_bound(analysers.begin(), analysers.end(), id, [](const auto& a, uint32_t x) { return a.first < x; });
  return it != analysers.end() && it->first == id ? it->second : 0u;
}

namespace {

// Ids the lowering makes nodes from stay below (kTapNodeBase − kEntityNodeBase) / 48 ≈ 67.4 million (lower.h nodeIdFor).
constexpr uint32_t kIdLimit = 67'400'000;
constexpr uint32_t kMinBase = 4096;

// What a member of a replicated group is (lane_replicate.h): copied per lane, or one for all lanes.
enum class Role : uint8_t { Cloned, Control, Analyser, Same };

// The analyser `d` is (a pass-through engine: meta::Type::analyser), or null.
const meta::Type* analyserType(const Device& d) {
  if (!isMetaDevice(d)) return nullptr;
  const meta::Type* t = meta::findType(metaDeviceType(d));
  return t != nullptr && t->analyser && t->chainInput >= 0 && !t->outputs.empty() ? t : nullptr;
}

// Whether `d` makes a signal of its own (noise, an oscillator, a source engine): N of them are not one N times.
bool generates(const Device& d) {
  if (isGroupDevice(d) || isValueDevice(d)) return false;
  if (isMetaDevice(d)) {
    const meta::Type* t = meta::findType(metaDeviceType(d));
    return t == nullptr || t->chainInput < 0;
  }
  if (!isAtomDevice(d)) return true;
  const auto atom = graph::AtomRegistry::builtin().find(atomDeviceName(d));
  return !atom || graph::atomSignature(*atom).category == graph::AtomCategory::Generator;
}

struct Group {
  const Device* device = nullptr;
  const Track* track = nullptr;
  uint32_t n = 0;
  bool oneIn = false;                              // In is one signal for every lane: the lanes are only on the controls
  std::array<DeviceId, kMaxReplicaLanes> inner{};  // the instances' groups
};

// A cable's source side.
struct Src {
  DeviceId from;
  std::string port;
  TrackId noteSource, mixerOut;
};
Src srcOf(const Wire& w) { return Src{w.from, w.port, w.noteSource, w.mixerOut}; }
void setSrc(Wire& w, const Src& s) {
  w.from = s.from;
  w.port = s.port;
  w.noteSource = s.noteSource;
  w.mixerOut = s.mixerOut;
}

enum class SK : uint8_t { Outside, In, Cloned, Control, Analyser, Same };
enum class TK : uint8_t { Outside, Out, Cloned, Control, Analyser, Same };
struct End {
  uint8_t kind = 0;
  uint32_t g = graph_none;
  static constexpr uint32_t graph_none = 0xFFFFFFFFu;
};

class Replicator {
public:
  Replicator(const Project& p, const LaneWidths& widths, LaneReplicas& rep) : p_(p), widths_(widths), rep_(rep) {}

  bool run(Project& out) {
    // Every block by id, with its track.
    forEachTrack(p_, [&](const Track& t, const Track*) {
      for (const DevicePtr& d : t.devices) byId_.emplace(d->id.value, std::pair<const Device*, const Track*>{d.get(), &t});
    });
    // The outermost replicated groups.
    for (const auto& [id, n] : widths_.replicated) {
      const auto it = byId_.find(id.value);
      if (it == byId_.end()) continue;
      bool inner = false;
      DeviceId g = it->second.first->group;
      for (uint32_t depth = 0; g.valid() && depth <= kMaxGroupDepth && !inner; ++depth) {
        inner = widths_.replicatedOf(g) != 0;
        const auto up = byId_.find(g.value);
        g = up != byId_.end() ? up->second.first->group : DeviceId{};
      }
      if (inner) continue;
      if (n < 2 || n > kMaxReplicaLanes) return false;
      Group x;
      x.device = it->second.first;
      x.track = it->second.second;
      x.n = n;
      groups_.push_back(x);
    }
    if (groups_.empty()) return false;
    // The id space: a power of two above every id the lowering makes nodes from.
    uint32_t most = 0;
    auto see = [&](uint32_t v) { most = std::max(most, v); };
    for (const TuningSlotPtr& s : *p_.tunings) see(s->id.value);
    for (const Wire& w : wiresOf(p_)) see(w.id.value);
    forEachTrack(p_, [&](const Track& t, const Track*) {
      see(t.id.value);
      for (const DevicePtr& d : t.devices) see(d->id.value);
      for (const LanePtr& l : t.lanes) see(l->id.value);
      for (const ClipSlot& c : t.clips) see(c.id.value);
      for (const TakeLanePtr& l : t.takes) see(l->id.value);
    });
    uint32_t base = kMinBase;
    while (base <= most && base < kIdLimit) base <<= 1;
    if (base > kIdLimit / kMaxReplicaLanes) return false;
    base_ = base;
    next_ = base * kMaxReplicaLanes;

    for (const Wire& w : wiresOf(p_))
      if (!w.toMixer() && !w.toRecordInput() && w.to.valid()) hasIn_.insert(w.to.value);
    for (uint32_t g = 0; g < groups_.size(); ++g) makeGroup(g);
    for (const Wire& w : wiresOf(p_)) process(w);
    if (next_ >= kIdLimit) return false;

    // The project: each track with a replicated group gets its new blocks; the cables in id order.
    out = p_;
    std::function<TrackPtr(const TrackPtr&)> walk = [&](const TrackPtr& tp) -> TrackPtr {
      TrackPtr t = tp;
      if (const auto it = tracks_.find(tp->id.value); it != tracks_.end()) {
        auto nt = std::make_shared<Track>(*tp);
        for (DevicePtr& d : nt->devices)
          if (const auto r = replaced_.find(d->id.value); r != replaced_.end()) d = r->second;
        nt->devices.insert(nt->devices.end(), it->second.begin(), it->second.end());
        t = std::move(nt);
      }
      if (t->children.empty()) return t;
      auto nt = std::make_shared<Track>(*t);
      for (TrackPtr& ch : nt->children) ch = walk(ch);
      return nt;
    };
    for (TrackPtr& t : out.tracks) t = walk(t);
    for (TrackPtr& t : out.returns) t = walk(t);
    if (out.master) out.master = walk(out.master);
    std::sort(wires_.begin(), wires_.end(), [](const Wire& a, const Wire& b) { return a.id < b.id; });
    out.wires = wires_.empty() ? nullptr : std::make_shared<const WireList>(std::move(wires_));
    std::sort(dropped_.begin(), dropped_.end());
    rep_.base = base_;
    rep_.helperBase = base_ * kMaxReplicaLanes;
    rep_.helperWires = std::move(anchors_);  // (made in ascending id order)
    rep_.dropped = std::move(dropped_);
    std::sort(members_.begin(), members_.end());
    rep_.members = std::move(members_);
    std::sort(analysers_.begin(), analysers_.end());
    rep_.analysers = std::move(analysers_);
    return true;
  }

private:
  std::vector<std::pair<uint32_t, uint32_t>> members_, analysers_;  // SL.5: LaneReplicas::members; analysers
  uint32_t helperId() { return next_ < kIdLimit ? next_++ : next_; }
  uint32_t copyId(uint32_t id, uint32_t k) const noexcept { return k == 0 ? id : base_ * k + id; }

  // A helper block `atom` in group `g` (an alias: channel, pack), with an optional `index` setting.
  DeviceId atom(uint32_t g, std::string_view name, double index = -1.0) {
    auto d = std::make_shared<Device>(*makeDevice(DeviceId{helperId()}, std::string(kAtomDevicePrefix) + std::string(name),
                                                  DeviceKind::AudioEffect));
    d->group = groups_[g].device->id;
    if (index >= 0.0) d->settings = {DeviceValue{"index", index}};
    const DeviceId id = d->id;
    tracks_[groups_[g].track->id.value].push_back(std::move(d));
    return id;
  }
  // A helper cable standing at `anchor`.
  void hwire(uint32_t anchor, const Src& from, DeviceId to, std::string_view param) {
    Wire w;
    w.id = WireId{helperId()};
    setSrc(w, from);
    w.to = to;
    w.param = std::string(param);
    anchors_.push_back(LaneReplicas::Anchor{w.id.value, anchor});
    wires_.push_back(std::move(w));
  }
  static Src out(DeviceId d) { return Src{d, "out", {}, {}}; }
  // pack(a, b) of two helper outputs.
  DeviceId pack2(uint32_t g, uint32_t anchor, const Src& a, const Src& b) {
    const DeviceId p = atom(g, "pack");
    hwire(anchor, a, p, "in0");
    hwire(anchor, b, p, "in1");
    return p;
  }
  // `x` as a left / right pair: pack(channel(x, first), channel(x, first + 1)). (first 0: the pair of a mono or stereo
  // signal — channel 1 of a mono signal is the signal.)
  DeviceId pairOf(uint32_t g, uint32_t anchor, const Src& x, uint32_t first) {
    const DeviceId l = atom(g, "channel", first), r = atom(g, "channel", first + 1.0);
    hwire(anchor, x, l, "x");
    hwire(anchor, x, r, "x");
    return pack2(g, anchor, out(l), out(r));
  }
  // The pack of `leaves` (helper outputs) in order.
  Src packAll(uint32_t g, uint32_t anchor, std::vector<Src> leaves) {
    while (leaves.size() > 1) {
      std::vector<Src> next;
      for (size_t i = 0; i + 1 < leaves.size(); i += 2) next.push_back(out(pack2(g, anchor, leaves[i], leaves[i + 1])));
      if (leaves.size() % 2 != 0) next.push_back(leaves.back());
      leaves = std::move(next);
    }
    return leaves.front();
  }

  // BR25.A2: the members of `g` that differ from lane to lane, when the lanes are only on its controls (In is one signal for
  // every lane): those a control with lanes or a lane cable from outside reaches, and those that make a signal of their own
  // or read one. The others give every lane the same: they are played once. All of them when In brings lanes. What is
  // directly in the group counts as one: a nested group with all it holds.
  std::unordered_set<uint32_t> laneMembers(Group& g, const std::vector<const Device*>& members) {
    const DeviceId gid = g.device->id;
    std::unordered_map<uint32_t, uint32_t> top;  // member → the one directly in the group that holds it (itself)
    std::unordered_map<uint32_t, uint32_t> parent;
    for (const Device* m : members) parent.emplace(m->id.value, m->group.value);
    for (const Device* m : members) {
      uint32_t t = m->id.value;
      for (uint32_t depth = 0; parent.at(t) != gid.value && depth <= kMaxGroupDepth; ++depth) t = parent.at(t);
      top.emplace(m->id.value, t);
    }
    std::unordered_set<uint32_t> tops, controls;  // what differs: of `top`; the controls (each by itself)
    bool all = false;
    for (const Device* m : members) {
      const MetaInstance* data = isMetaDevice(*m) ? m->metaAt("") : nullptr;
      if (generates(*m) || (data != nullptr && data->hasLanes()) || (isValueDevice(*m) && (laneOffsetMask(*m) != 0 || laneSpread(*m).on)))
        tops.insert(top.at(m->id.value));
      if (isValueDevice(*m) && (laneOffsetMask(*m) != 0 || laneSpread(*m).on)) controls.insert(m->id.value);
    }
    for (bool grew = true; grew && !all;) {
      grew = false;
      for (const Wire& w : wiresOf(p_)) {
        if (w.toMixer() || w.toRecordInput() || !w.to.valid()) continue;
        const bool lanes = widths_.of(w.id) != 0;
        if (w.to == gid) {
          all = all || (lanes && w.param != kGroupOutPort);
          continue;
        }
        const auto to = top.find(w.to.value);
        if (to == top.end() || (tops.count(to->second) != 0 && (controls.count(w.to.value) != 0 || !isValueDevice(*byId_.at(w.to.value).first)))) continue;
        const bool in = w.from == gid && w.port == kGroupInPort;
        const auto from = w.fromNoteSource() || w.fromMixerOut() ? top.end() : top.find(w.from.value);
        // (behind an analyser, which hears every lane, a block reads what drives it: per lane)
        if (from != top.end() ? tops.count(from->second) != 0 || analyserType(*byId_.at(w.from.value).first) != nullptr : lanes && !in) {
          grew = tops.insert(to->second).second || grew;
          if (isValueDevice(*byId_.at(w.to.value).first)) grew = controls.insert(w.to.value).second || grew;
        }
      }
    }
    g.oneIn = !all;
    std::unordered_set<uint32_t> found;
    for (const auto& [m, t] : top)
      if (all || tops.count(t) != 0) found.insert(m);
    for (const Device* m : members)
      if (!all && isValueDevice(*m) && controls.count(m->id.value) == 0) sameControls_.insert(m->id.value);
    return found;
  }

  void makeGroup(uint32_t gi) {
    Group& g = groups_[gi];
    const Device& gd = *g.device;
    const uint32_t gid = gd.id.value;
    std::vector<DevicePtr>& added = tracks_[g.track->id.value];
    where_.emplace(gid, gi);
    // The group itself: no longer a stereo input, marked as the lowering's.
    {
      auto x = std::make_shared<Device>(gd);
      std::erase_if(x->settings, [](const DeviceValue& v) { return v.name == kStereoInputSetting || v.name == kLaneReplicaSetting; });
      const DeviceValue mark{std::string(kLaneReplicaSetting), static_cast<double>(g.n)};
      x->settings.insert(std::lower_bound(x->settings.begin(), x->settings.end(), mark,
                                          [](const DeviceValue& a, const DeviceValue& b) { return a.name < b.name; }),
                         mark);
      replaced_[gid] = std::move(x);
    }
    // The instances' groups.
    for (uint32_t k = 0; k < g.n; ++k) {
      auto x = std::make_shared<Device>(*doc::makeGroup(DeviceId{helperId()}));
      x->group = gd.id;
      x->name = "Lane " + std::to_string(k + 1);
      g.inner[k] = x->id;
      added.push_back(std::move(x));
    }
    // The members: instance 0 is the document's blocks (those directly in the group move into its instance group),
    // instance k a copy of every block that is not shared.
    const std::vector<const Device*> members = groupMembersDeep(g.track->devices, gd.id);
    const std::unordered_set<uint32_t> laned = laneMembers(g, members);
    for (const Device* m : members) {
      where_.emplace(m->id.value, gi);
      roles_.emplace(m->id.value, isValueDevice(*m)                    ? Role::Control
                                  : analyserType(*m) != nullptr        ? Role::Analyser
                                  : laned.count(m->id.value) != 0      ? Role::Cloned
                                                                       : Role::Same);
    }
    for (const Device* m : members) {
      if (m->group == gd.id) {
        auto x = std::make_shared<Device>(*m);
        x->group = g.inner[0];
        replaced_[m->id.value] = std::move(x);
      }
      if (roles_.at(m->id.value) != Role::Cloned) continue;
      members_.emplace_back(m->id.value, g.n);  // SL.5
      for (uint32_t k = 1; k < g.n; ++k) {
        auto x = std::make_shared<Device>(*m);
        x->id = DeviceId{copyId(m->id.value, k)};
        x->group = m->group == gd.id ? g.inner[k] : DeviceId{copyId(m->group.value, k)};
        x->panel = nullptr;  // (a face shows instance 0: its bindings name the document's blocks)
        added.push_back(std::move(x));
      }
    }
    // In → lane k's pair → instance k; instance k's output as a pair → the pack of all lanes → Out.
    const Src in{gd.id, std::string(kGroupInPort), {}, {}};
    std::vector<Src> outs;
    for (uint32_t k = 0; k < g.n; ++k) {
      hwire(gid, out(pairOf(gi, gid, in, 2 * k)), g.inner[k], kMainPort);
      outs.push_back(out(pairOf(gi, gid, Src{g.inner[k], std::string(kMainPort), {}, {}}, 0)));
    }
    hwire(gid, packAll(gi, gid, std::move(outs)), gd.id, kGroupOutPort);
  }

  End sourceEnd(const Wire& w) const {
    if (w.fromNoteSource() || w.fromMixerOut() || !w.from.valid()) return End{static_cast<uint8_t>(SK::Outside)};
    const auto it = where_.find(w.from.value);
    if (it == where_.end()) return End{static_cast<uint8_t>(SK::Outside)};
    const Group& g = groups_[it->second];
    if (w.from == g.device->id)  // (its main output: an ordinary source)
      return w.port == kGroupInPort ? End{static_cast<uint8_t>(SK::In), it->second} : End{static_cast<uint8_t>(SK::Outside)};
    switch (roles_.at(w.from.value)) {
      case Role::Control: return End{static_cast<uint8_t>(SK::Control), it->second};
      case Role::Analyser: {
        // (only its pass-through output is its input; a cable from another port is the one engine's)
        const meta::Type* t = analyserType(*byId_.at(w.from.value).first);
        const bool main = w.port.empty() || (t != nullptr && w.port == t->outputs.front().name);
        return main ? End{static_cast<uint8_t>(SK::Analyser), it->second} : End{static_cast<uint8_t>(SK::Outside)};
      }
      case Role::Same: return End{static_cast<uint8_t>(SK::Same), it->second};
      case Role::Cloned: break;
    }
    return End{static_cast<uint8_t>(SK::Cloned), it->second};
  }
  End targetEnd(const Wire& w) const {
    if (w.toMixer() || w.toRecordInput() || !w.to.valid()) return End{static_cast<uint8_t>(TK::Outside)};
    const auto it = where_.find(w.to.value);
    if (it == where_.end()) return End{static_cast<uint8_t>(TK::Outside)};
    const Group& g = groups_[it->second];
    if (w.to == g.device->id)  // (its main input: the lane cable itself)
      return w.param == kGroupOutPort ? End{static_cast<uint8_t>(TK::Out), it->second} : End{static_cast<uint8_t>(TK::Outside)};
    switch (roles_.at(w.to.value)) {
      case Role::Control: return End{static_cast<uint8_t>(TK::Control), it->second};
      case Role::Analyser: return End{static_cast<uint8_t>(TK::Analyser), it->second};
      case Role::Same: return End{static_cast<uint8_t>(TK::Same), it->second};
      case Role::Cloned: break;
    }
    return End{static_cast<uint8_t>(TK::Cloned), it->second};
  }

  // A control that is one value for every lane: no lane value, no cable into it (or none that differs: laneMembers).
  bool plain(const Device& v) const {
    if (sameControls_.count(v.id.value) != 0) return true;
    return hasIn_.count(v.id.value) == 0 && laneOffsetMask(v) == 0 && !laneSpread(v).on;
  }
  // Lane k of the source side of `s`, a cable from inside group `e.g` (not an analyser's).
  Src laneSrc(const Wire& s, const End& e, uint32_t k) {
    const Group& g = groups_[e.g];
    switch (static_cast<SK>(e.kind)) {
      case SK::In: return Src{g.inner[k], std::string(kGroupInPort), {}, {}};
      case SK::Cloned: return Src{DeviceId{copyId(s.from.value, k)}, s.port, {}, {}};
      case SK::Control: {
        const Device& v = *byId_.at(s.from.value).first;
        if (plain(v)) return srcOf(s);
        auto [it, fresh] = picks_.try_emplace({s.from.value, s.port});
        if (fresh)
          for (uint32_t i = 0; i < g.n; ++i) {
            // Lane i's value (of one value: that value); a stereo control's is a pair, each ear its own.
            if (stereoValueBlock(v)) {
              it->second[i] = pairOf(e.g, s.from.value, srcOf(s), 2 * i);
            } else {
              it->second[i] = atom(e.g, "channel", 2.0 * i);
              hwire(s.from.value, srcOf(s), it->second[i], "x");
            }
          }
        return out(it->second[k]);
      }
      case SK::Same:
      case SK::Outside:
      case SK::Analyser: break;
    }
    return srcOf(s);
  }
  // The lanes of the instances' output `s`.from.`s`.port packed in lane order as pairs (N stereo lanes).
  Src gather(const Wire& s, uint32_t gi) {
    auto [it, fresh] = gathers_.try_emplace({s.from.value, s.port});
    if (fresh) {
      std::vector<Src> pairs;
      for (uint32_t k = 0; k < groups_[gi].n; ++k)
        pairs.push_back(out(pairOf(gi, s.id.value, Src{DeviceId{copyId(s.from.value, k)}, s.port, {}, {}}, 0)));
      it->second = packAll(gi, s.id.value, std::move(pairs));
    }
    return it->second;
  }
  // Lane k's pair of the lane cable `whole`, for group gi.
  const std::array<DeviceId, kMaxReplicaLanes>& split(const Src& whole, uint32_t gi, uint32_t anchor) {
    auto [it, fresh] = splits_.try_emplace({gi, whole.from.value, whole.port, whole.noteSource.value, whole.mixerOut.value});
    if (fresh)
      for (uint32_t k = 0; k < groups_[gi].n; ++k) it->second[k] = pairOf(gi, anchor, whole, 2 * k);
    return it->second;
  }
  bool sameTrack(const Wire& s, const Track& t) const {
    if (s.fromMixerOut()) return false;
    if (s.fromNoteSource()) return s.noteSource == t.id;
    const auto it = byId_.find(s.from.value);
    return it != byId_.end() && it->second.second == &t;
  }
  // The cables into the chain input of analyser `a`.
  std::vector<const Wire*> driversOf(DeviceId a) const {
    std::vector<const Wire*> found;
    const meta::Type* t = analyserType(*byId_.at(a.value).first);
    if (t == nullptr) return found;
    const std::string_view in = t->inputs[static_cast<size_t>(t->chainInput)].name;
    for (const Wire& w : wiresOf(p_))
      if (w.to == a && !w.toMixer() && !w.toRecordInput() && (w.param.empty() || w.param == in)) found.push_back(&w);
    return found;
  }

  // Whether analyser `a` hears lanes that differ: some cable into it leaves a block of the instances, or In where that
  // brings lanes. (Else one signal: In, what is played once, another analyser's output, something from outside.)
  bool hearsLanes(DeviceId a) {
    const auto [it, fresh] = hears_.try_emplace(a.value, false);
    if (!fresh) return it->second;
    const uint32_t gi = where_.at(a.value);
    const Group& g = groups_[gi];
    for (const Wire* w : driversOf(a)) {
      const End s = sourceEnd(*w);
      const SK sk = static_cast<SK>(s.kind);
      if (s.g == gi && (sk == SK::Cloned || (sk == SK::In && !g.oneIn))) it->second = true;
    }
    if (it->second) analysers_.emplace_back(a.value, g.n);
    return it->second;
  }

  // Cable `w` into a block of the instances of group t.g (its Out, an analyser): one cable per lane, from lane k of what the
  // source side of `src` carries (`src` is `w`, or — behind an analyser, which passes its input on — a cable into it).
  void perLane(const Wire& w, const Wire& src, const End& t, uint32_t depth, uint32_t& paths) {
    const End s = sourceEnd(src);
    const Group& g = groups_[t.g];
    if (s.g == t.g && static_cast<SK>(s.kind) == SK::Analyser) {
      if (depth < kMaxGroupDepth)
        for (const Wire* d : driversOf(src.from)) perLane(w, *d, t, depth + 1, paths);
      return;
    }
    const uint32_t path = paths++;
    std::array<Src, kMaxReplicaLanes> lane;
    if (s.g == t.g && static_cast<SK>(s.kind) != SK::Outside) {
      for (uint32_t k = 0; k < g.n; ++k) lane[k] = laneSrc(src, s, k);
    } else {
      // From outside the group (or another replicated group's instances: their lanes packed): a cable of the same N
      // stereo lanes on this track is split by lane; anything else is the same for every instance.
      const bool packed = static_cast<SK>(s.kind) == SK::Cloned;
      const Src whole = packed ? gather(src, s.g) : srcOf(src);
      const bool lanes = sameTrack(src, *g.track) &&
                         (packed ? groups_[s.g].n == g.n : widths_.shapeOf(src.id) == LaneShape{static_cast<uint16_t>(g.n), true});
      if (lanes) {
        const auto& pairs = split(whole, t.g, w.id.value);
        for (uint32_t k = 0; k < g.n; ++k) lane[k] = out(pairs[k]);
      } else {
        for (uint32_t k = 0; k < g.n; ++k) lane[k] = whole;
      }
    }
    const TK tk = static_cast<TK>(t.kind);
    for (uint32_t k = 0; k < g.n; ++k) {
      Wire x = w;
      x.tap.reset();
      x.route.clear();  // CB.1 (view only)
      if (path == 0) {
        x.id = WireId{copyId(w.id.value, k)};
      } else {  // (a second cable into the analyser behind it: its own ids)
        x.id = WireId{helperId()};
        anchors_.push_back(LaneReplicas::Anchor{x.id.value, w.id.value});
      }
      setSrc(x, lane[k]);
      x.to = tk == TK::Out ? g.inner[k] : tk == TK::Analyser ? w.to : DeviceId{copyId(w.to.value, k)};
      wires_.push_back(std::move(x));
    }
  }

  void process(const Wire& w) {
    const End t = targetEnd(w);
    const End s = sourceEnd(w);
    const TK tk = static_cast<TK>(t.kind);
    const SK sk = static_cast<SK>(s.kind);
    if (tk == TK::Out || tk == TK::Cloned || (tk == TK::Analyser && hearsLanes(w.to))) {
      uint32_t paths = 0;
      perLane(w, w, t, 0, paths);
      if (paths == 0) dropped_.push_back(w.id);  // (behind an analyser nothing drives)
      return;
    }
    // Into a control, an analyser that hears one signal, or anything outside the instances: one cable, as it is — from a
    // block of the instances their lanes packed (N stereo lanes).
    Wire x = w;
    if (sk == SK::Cloned) setSrc(x, gather(w, s.g));
    else if ((tk == TK::Same || tk == TK::Analyser) && sk == SK::In && s.g == t.g)
      setSrc(x, laneSrc(w, s, 0));  // (every lane's pair is the same)
    wires_.push_back(std::move(x));
  }

  const Project& p_;
  const LaneWidths& widths_;
  LaneReplicas& rep_;
  uint32_t base_ = 0, next_ = 0;
  std::vector<Group> groups_;
  std::unordered_map<uint32_t, std::pair<const Device*, const Track*>> byId_;
  std::unordered_map<uint32_t, uint32_t> where_;  // a replicated group or a block inside it → groups_
  std::unordered_map<uint32_t, Role> roles_;
  std::unordered_map<uint32_t, bool> hears_;      // hearsLanes
  std::unordered_set<uint32_t> hasIn_, sameControls_;
  std::unordered_map<uint32_t, DevicePtr> replaced_;             // document blocks that change (by id)
  std::unordered_map<uint32_t, std::vector<DevicePtr>> tracks_;  // track id → the blocks added to it
  std::vector<Wire> wires_;
  std::vector<LaneReplicas::Anchor> anchors_;
  std::vector<WireId> dropped_;
  std::map<std::pair<uint32_t, std::string>, std::array<DeviceId, kMaxReplicaLanes>> picks_;
  std::map<std::pair<uint32_t, std::string>, Src> gathers_;
  std::map<std::tuple<uint32_t, uint32_t, std::string, uint32_t, uint32_t>, std::array<DeviceId, kMaxReplicaLanes>> splits_;
};

}  // namespace

bool replicateLanes(const Project& p, const LaneWidths& widths, Project& out, LaneReplicas& rep) {
  if (widths.replicated.empty()) return false;
  return Replicator(p, widths, rep).run(out);
}

}  // namespace pq::doc
