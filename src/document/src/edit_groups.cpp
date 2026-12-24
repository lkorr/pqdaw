// Group edit builders (TX.groups; model.h "Groups"): pq/document/edit_ops.h, "Groups". TX.groups-fix1: groups where the
// notes or voices reach, switched-off and unplugged devices inside the series, the series' wires as chain links.
#include <algorithm>
#include <optional>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/devices.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/main_path.h"
#include "pq/document/lower.h"
#include "pq/document/meta.h"
#include "pq/meta/registry.h"
#include "pq/document/edit_devices.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

// A device's place in a series: the input its chain feeds and the output it gives on (names; "" = none).
struct ChainPorts {
  std::string in, out;
};

ChainPorts chainPortsOf(const Device& d, const DeviceLibrary& lib) {
  ChainPorts c;
  if (isMetaDevice(d)) {
    const meta::Type* t = meta::findType(metaDeviceType(d));
    if (t == nullptr) return c;
    const int32_t i = metaChainInput(d, *t);
    if (i >= 0) c.in = std::string(t->inputs[static_cast<size_t>(i)].name);
    if (!t->outputs.empty()) c.out = std::string(t->outputs.front().name);
    return c;
  }
  const graph::Patch* p = lib.patchOf(d);
  if (p == nullptr) return c;
  // The lowering's rule (lower.cpp effectCall): the first non-const `in`, the first `out`.
  for (graph::NodeIndex v = 0; v < p->nodeCount(); ++v) {
    const graph::Node& n = p->node(v);
    if (n.kind == graph::NodeKind::Input && c.in.empty() && p->outputType(v, 0).rate != graph::Rate::Const)
      c.in = p->nodeName(v);
    else if (n.kind == graph::NodeKind::Output && c.out.empty())
      c.out = p->nodeName(v);
  }
  return c;
}

std::string displayName(const Device& d, const DeviceLibrary& lib) {
  if (!d.name.empty()) return d.name;
  if (const DeviceInfo* i = lib.infoOf(d)) return i->name;
  return d.patch;
}

// One link of a series as a wire: (from, port) → (to, param).
struct Link {
  DeviceId from;
  std::string port;
  DeviceId to;
  std::string param;
  bool same(const Wire& w) const noexcept {
    return !w.fromNoteSource() && w.from == from && w.port == port && w.to == to && w.param == param;
  }
};

// The links a series `series` (chain order) makes inside group `gid` — Ctrl+G's rule, the chain's flow as wires: the
// signal so far starts at In; a device whose chain is plugged in takes it (a link into its chain input) and gives its
// main output on — switched off too: a switched-off free device passes its chain input there (lower.h "Free devices"),
// as the chain passes it by —; an unplugged device takes nothing and gives its output on (the signal so far ends there,
// as in the chain); the last signal goes to Out. An error names what has no such form: a switched-off device that is
// unplugged (the chain passes it by, but no wire into it could), a device with no output, and a device no link touches
// (nothing would say where it sits in the series).
Result<std::vector<Link>> seriesLinks(DeviceId gid, std::span<const Device* const> series, const DeviceLibrary& lib,
                                      const char* verb) {
  std::vector<Link> links;
  DeviceId at = gid;
  std::string port(kGroupInPort);
  for (const Device* d : series) {
    // IG.1-2: a stock instrument or Instrument Rack takes the notes at its main input and gives its sound at its main
    // output (an instrument group's In → it → Out: main ports, as createTrack wires one).
    if (d->kind == DeviceKind::Instrument && !isMetaDevice(*d)) {
      links.push_back(Link{at, port, d->id, std::string(kMainPort)});
      at = d->id;
      port = std::string(kMainPort);
      continue;
    }
    const ChainPorts c = chainPortsOf(*d, lib);
    if (c.out.empty())
      return Error{ErrorCode::InvalidArgument, std::string(verb) + displayName(*d, lib) + " has no output to pass on", {}};
    if (!c.in.empty()) {
      links.push_back(Link{at, port, d->id, c.in});
    } else if (!d->active) {
      return Error{ErrorCode::InvalidArgument,
                   std::string(verb) + displayName(*d, lib) +
                       " is switched off and unplugged: the chain passes it by, but no wire into it could carry the "
                       "series past it; plug it in, switch it on or leave it out",
                   {}};
    }
    at = d->id;
    port = c.out;
  }
  links.push_back(Link{at, port, gid, std::string(kGroupOutPort)});
  for (const Device* d : series)
    if (std::none_of(links.begin(), links.end(), [&](const Link& l) { return l.from == d->id || l.to == d->id; }))
      return Error{ErrorCode::InvalidArgument,
                   std::string(verb) + displayName(*d, lib) +
                       " takes no chain signal (unplugged) and its output goes nowhere (the next device is unplugged "
                       "too): nothing in a group would say where it sits in the series; leave it out",
                   {}};
  return links;
}

Wire chainWire(IdSource& ids, const Link& l) {
  Wire w;
  w.id = ids.wire();
  w.from = l.from;
  w.port = l.port;
  w.to = l.to;
  w.param = l.param;
  w.law = WireLaw::Raw;
  w.chain = true;  // TX.groups-fix1: planned first and summed first, as the chain's own link (model.h "Modulation wires")
  return w;
}

// The wire states of `p` after `e` (the edit applied to a scratch snapshot), or an error when the edit does not apply.
Result<std::vector<WireState>> statesAfter(const Snapshot& p, const Edit& e, const DeviceLibrary& lib) {
  ChangeSet cs;
  Result<Snapshot> next = apply(p, e.command, cs);
  if (!next) return std::move(next).error();
  return wireStates(**next, lib);
}

// SW.B2: a nested group's split / merged series links must not change the sound: every wire of `p` plays as it did
// after `e`, and every new one plays (lowered). Else the edit's error, worded for `verb` ("Group" / "Ungroup").
std::optional<Error> soundChanged(const Snapshot& p, const Edit& e, const DeviceLibrary& lib, std::string_view verb) {
  const std::vector<WireState> before = wireStates(*p, lib);
  Result<std::vector<WireState>> after = statesAfter(p, e, lib);
  if (!after) return std::move(after).error();
  for (const WireState& s : *after) {
    const auto old = std::find_if(before.begin(), before.end(), [&](const WireState& x) { return x.id == s.id; });
    if (old == before.end() ? s.status != WireStatus::Lowered : old->status != s.status)
      return Error{ErrorCode::InvalidArgument,
                   std::string(verb) + ": a feedback loop runs through these devices; it would move its 1-sample delay "
                                       "(QUESTIONS Q?-TX.groups-a)",
                   {}};
  }
  return std::nullopt;
}

// What the note source gives input `param` of `d` (a chain input at the note source; lower.h "Groups": the In
// terminal of a group there gives the same): its meaning, Signal for anything that reads none.
meta::Reads noteReads(const Device& d, std::string_view param) {
  if (!isMetaDevice(d)) return meta::Reads::Signal;
  const meta::Type* t = meta::findType(metaDeviceType(d));
  if (t == nullptr) return meta::Reads::Signal;
  const int32_t i = t->inputIndex(param);
  return i < 0 ? meta::Reads::Signal : t->inputs[static_cast<size_t>(i)].reads;
}

}  // namespace

EditResult groupInCircuit(const Snapshot& snap, IdSource& ids, const DeviceLibrary& lib, std::span<const DeviceId> devices) {
  const Project& p = *snap;
  if (devices.empty()) return invalid("Group: nothing selected");
  const Track* track = nullptr;
  std::vector<const Device*> picked;
  for (const DeviceId id : devices) {
    const DeviceLoc l = findDevice(p, id);
    if (!l.track) return notFound("Group: device not found");
    if (track != nullptr && l.track != track) return invalid("Group: the devices are on different tracks (a group is one track's)");
    track = l.track;
    if (std::find(picked.begin(), picked.end(), l.device) != picked.end()) continue;
    picked.push_back(l.device);
  }
  const std::vector<DevicePtr>& list = track->devices;
  // BR22.H: a block inside a selected group is there already (a box dragged round an opened Math selects its circuit's
  // atoms too): the group takes it along.
  const std::vector<const Device*> all = picked;
  std::erase_if(picked, [&](const Device* d) {
    DeviceId up = d->group;
    for (uint32_t k = 0; up.valid() && k <= kMaxGroupDepth; ++k) {
      const int32_t gi = track->deviceIndex(up);
      if (gi < 0) return false;
      const Device* g = list[static_cast<size_t>(gi)].get();
      if (std::find(all.begin(), all.end(), g) != all.end()) return true;
      up = g->group;
    }
    return false;
  });
  // GU.2 (model.h "Groups"): groups nest. The new group goes where the selection is — every selected block must sit
  // in the same group (or in none): it becomes a member there (`parent`) and the selection its members, wires as they
  // are (they name devices, not containers: the sound cannot change). A selected group takes its contents with it. An
  // instrument is not nested into a new group: what follows it would run per note instead of on the sum of its voices.
  // BR22.C: a block that reads the notes' pitch only (a Phase Accumulator module: instrument_groups.h playsWholeNotes)
  // is a part of an instrument, not one: grouped, the new group takes the notes and hands them on (below).
  const DeviceId parent = picked.front()->group;
  for (const Device* d : picked) {
    if (d->group != parent)
      return invalid("Group: the devices are in different groups; select blocks of one capsule (or of none)");
    if (isGroupDevice(*d) && isInstrumentGroup(p, d->id) && playsWholeNotes(track->devices, d->id))
      return invalid("Group: " + displayName(*d, lib) + " is an instrument group (fed notes); it stays outermost");
  }
  if (parent.valid()) {
    uint32_t depth = 1;
    for (DeviceId at = parent; at.valid() && depth <= kMaxGroupDepth; ++depth) {
      const int32_t gi = track->deviceIndex(at);
      at = gi >= 0 ? track->devices[static_cast<size_t>(gi)]->group : DeviceId{};
    }
    if (depth > kMaxGroupDepth) return invalid("Group: groups nest at most " + std::to_string(kMaxGroupDepth) + " deep");
    const DeviceId gid = ids.device();
    Edit e = makeEdit("Group");
    Batch& b = batchOf(e);
    size_t at = list.size();
    for (size_t i = 0; i < list.size(); ++i)
      if (std::find(picked.begin(), picked.end(), list[i].get()) != picked.end()) at = std::min(at, i);
    DevicePtr g = makeGroup(gid);
    {
      auto x = std::make_shared<Device>(*g);
      x->group = parent;
      g = std::move(x);
    }
    b.commands.push_back(AddDevice{track->id, std::move(g), static_cast<uint32_t>(at)});
    for (const Device* d : picked) b.commands.push_back(SetDeviceGroup{d->id, gid});
    // SW.B2: the capsule's own series (its chain links) may run through the selection. A chain link joins one group's
    // terminals and members (checks.cpp chainLinkProblem), so a link that now crosses the new group's edge is split at
    // it: into the group's main input and on from its In terminal (entering), into its Out terminal and on from its main
    // output (leaving) — the group passes both straight through, as a nested group in its parent's series does. The
    // outer half keeps the link's id. One entering and one leaving link at most (a group has one In and one Out).
    auto isPicked = [&](DeviceId id) {
      return std::any_of(picked.begin(), picked.end(), [&](const Device* d) { return d->id == id; });
    };
    const Wire* entering = nullptr;
    const Wire* leaving = nullptr;
    for (const Wire& w : wiresOf(p)) {
      if (!w.chain || w.fromNoteSource() || w.toMixer()) continue;
      const bool from = isPicked(w.from), to = isPicked(w.to);
      if (from == to) continue;
      // (only the capsule's own series: a picked group's own links run to its members, inside it)
      const int32_t oi = track->deviceIndex(to ? w.from : w.to);
      if (oi < 0) continue;
      const Device& other = *list[static_cast<size_t>(oi)];
      if (other.group != parent && other.id != parent) continue;
      const Wire*& slot = to ? entering : leaving;
      if (slot != nullptr)
        return invalid(std::string("Group: the selection takes several links of its group's series ") +
                       (to ? "into it" : "out of it") + "; a group has one In and one Out: select one stretch of the series");
      slot = &w;
    }
    auto split = [&](const Wire& w, Link outer, Link inner, bool outerFirst) {
      b.commands.push_back(RemoveWire{w.id});
      Wire o = chainWire(ids, outer);
      o.id = w.id;
      Wire i = chainWire(ids, inner);
      b.commands.push_back(AddWire{outerFirst ? o : i});
      b.commands.push_back(AddWire{outerFirst ? i : o});
      e.wires.push_back(i.id);
    };
    if (entering != nullptr)
      split(*entering, Link{entering->from, entering->port, gid, std::string(kMainPort)},
            Link{gid, std::string(kGroupInPort), entering->to, entering->param}, true);
    if (leaving != nullptr)
      split(*leaving, Link{gid, std::string(kMainPort), leaving->to, leaving->param},
            Link{leaving->from, leaving->port, gid, std::string(kGroupOutPort)}, false);
    e.devices.push_back(gid);
    e.tracks.push_back(track->id);
    if (entering != nullptr || leaving != nullptr)  // the sound must not change (as below)
      if (std::optional<Error> why = soundChanged(snap, e, lib, "Group")) return std::move(*why);
    return e;
  }
  const bool midi = track->kind == TrackKind::Midi;
  // TX.all-free: the selected blocks on the main path in signal order (S: a stretch of it) and the others (F).
  const MainPath path = mainPath(p, *track);
  std::vector<const Device*> series, freeOnes;
  std::vector<size_t> seriesAt;  // their places on the path
  size_t firstIndex = list.size();
  for (size_t i = 0; i < list.size(); ++i)
    if (std::find(picked.begin(), picked.end(), list[i].get()) != picked.end()) firstIndex = std::min(firstIndex, i);
  for (size_t i = 0; i < path.blocks.size(); ++i)
    if (std::find(picked.begin(), picked.end(), path.blocks[i]) != picked.end()) {
      series.push_back(path.blocks[i]);
      seriesAt.push_back(i);
    }
  for (const Device* d : picked)
    if (!path.contains(d->id)) freeOnes.push_back(d);
  for (size_t k = 1; k < seriesAt.size(); ++k)
    if (seriesAt[k] != seriesAt[k - 1] + 1)
      return invalid("Group: the devices on the path must be next to each other (a group takes their place on it)");
  // The group's place in the list (only where an unplaced block is drawn): the first selected block's.
  size_t groupIndex = firstIndex;
  if (!series.empty())
    for (size_t i = 0; i < list.size(); ++i)
      if (list[i].get() == series.front()) groupIndex = i;
  // TX.groups-fix1: what reaches the group is what reached the first series device (meta.h chainStages). Notes or
  // voices: the group continues them (lower.h "Groups"), so the series must be exactly a stretch of the voice run —
  // meta modules that each continue the voices; the run's sum (before a stock device, at an unplugged device) cannot
  // be inside a group.
  std::vector<DevicePtr> pathList = flowOrder(*track, path);
  pathList.resize(path.blocks.size());
  const ChainSignal reaching =
      series.empty() ? ChainSignal::Audio : chainSignalAt(p, pathList, midi, static_cast<uint32_t>(seriesAt.front()), series.front());
  const bool voiced = reaching == ChainSignal::Notes || reaching == ChainSignal::Voices;
  bool throughModules = false;  // BR22.C: a module (a group) in the run: per note inside the group, summed before it
  if (voiced) {
    const std::vector<ChainStage> stages = chainStages(p, pathList, midi);
    auto stageOf = [&](const Device* d) -> const ChainStage* {
      for (const ChainStage& s : stages)
        if (s.device == d) return &s;
      return nullptr;
    };
    bool seenActive = false;
    for (const Device* d : series) {
      if (!d->active) {
        if (!seenActive && reaching == ChainSignal::Notes)
          return invalid("Group: " + displayName(*d, lib) +
                         " is switched off where the notes arrive: the chain gives the notes to the device after it, "
                         "read by what that one's input means; switch it on or leave it out");
        continue;
      }
      // BR22.C: a module where the notes arrive, or after them: the group's In hands it the notes, its output passes per
      // note (lower.h "Nested groups").
      if (reaching == ChainSignal::Notes && isGroupDevice(*d)) {
        seenActive = throughModules = true;
        continue;
      }
      const ChainStage* s = stageOf(d);
      const ChainSignal want = seenActive ? ChainSignal::Voices : reaching;
      // IG.1-2: a stock instrument (or Instrument Rack) where the notes arrive: the group becomes its instrument group.
      if (!seenActive && reaching == ChainSignal::Notes && d->kind == DeviceKind::Instrument && !isMetaDevice(*d)) {
        seenActive = true;
        continue;
      }
      if (!isMetaDevice(*d))
        return invalid("Group: the voices are summed before " + displayName(*d, lib) +
                       (reaching == ChainSignal::Notes && !seenActive ? " (the notes reach it, and it plays none)"
                                                                      : " (a stock device takes their sum)") +
                       ", which a group cannot do inside; group the meta modules before it, or the devices from it on");
      if (s == nullptr || (throughModules ? s->input < 0 : s->in != want))
        return invalid("Group: " + displayName(*d, lib) + " is unplugged: " +
                       (seenActive ? "the voices end before it (the chain sums them there)"
                                   : "the notes reach nothing there (the track plays no voices)") +
                       ", which a group cannot do inside; plug it in or leave it out");
      seenActive = true;
    }
  }
  const DeviceId gid = ids.device();
  std::vector<Link> links;
  if (!series.empty()) {
    Result<std::vector<Link>> made = seriesLinks(gid, series, lib, "Group: ");
    if (!made) return std::move(made).error();
    links = std::move(*made);
  }
  Edit e = makeEdit("Group");
  Batch& b = batchOf(e);
  // TX.all-free: the group takes the series' place on the main path. Its links P0 … Pn (P0 into the first, Pn out of
  // the last; none past the end of a broken path) go; the group's own come in with P0's and Pn's ids, and each chain
  // link between two series devices takes the id of the path link it stands for — so ungrouping (which gives every id
  // back) restores the very document.
  std::vector<const Wire*> pathLinks;  // P0 … Pn
  if (!series.empty())
    for (size_t k = 0; k <= series.size(); ++k)
      if (seriesAt.front() + k < path.links.size()) pathLinks.push_back(findWire(p, path.links[seriesAt.front() + k]));
  b.commands.push_back(AddDevice{track->id, makeGroup(gid), static_cast<uint32_t>(groupIndex)});
  for (const Wire* w : pathLinks) b.commands.push_back(RemoveWire{w->id});
  if (!pathLinks.empty()) {
    Wire in = mainLink(ids, endFrom(*pathLinks.front()), End{gid, {}});
    in.id = pathLinks.front()->id;
    b.commands.push_back(AddWire{in});
    if (pathLinks.size() == series.size() + 1) {
      Wire out = mainLink(ids, End{gid, {}}, endTo(*pathLinks.back()));
      out.id = pathLinks.back()->id;
      b.commands.push_back(AddWire{out});
    }
  }
  for (const Device* d : picked) b.commands.push_back(SetDeviceGroup{d->id, gid});
  // A path link P_k between two series devices with no chain link standing for it (the next device is unplugged: the
  // signal so far ends there) gives its id to the group's In / Out links instead, in that order (ungroupInCircuit
  // takes them back the same way).
  std::vector<WireId> spare;
  for (size_t k = 1; k < series.size() && k < pathLinks.size(); ++k)
    if (std::none_of(links.begin(), links.end(), [&](const Link& l) { return l.from == series[k - 1]->id && l.to == series[k]->id; }))
      spare.push_back(pathLinks[k]->id);
  size_t nextSpare = 0;
  // The series as chain links (Wire::chain): planned and summed before every other wire, as the path's links are.
  std::vector<WireId> inactiveIn;  // In links at the note source into an input that reads no note signal
  for (const Link& l : links) {
    for (const Wire& x : wiresOf(p))
      if (l.same(x))
        return invalid("Group: a wire already joins those ports beside the chain (it would play once instead of twice); "
                       "delete it first");
    Wire w = chainWire(ids, l);
    // A link between two series devices s_k → s_k+1 stands for the path link P_k.
    for (size_t k = 1; k < series.size() && k < pathLinks.size(); ++k)
      if (l.from == series[k - 1]->id && l.to == series[k]->id) w.id = pathLinks[k]->id;
    if ((l.from == gid || l.to == gid) && nextSpare < spare.size()) w.id = spare[nextSpare++];
    if (reaching == ChainSignal::Notes && l.from == gid) {
      const DeviceLoc t = findDevice(p, l.to);
      const meta::Reads r = t.device != nullptr ? noteReads(*t.device, l.param) : meta::Reads::Signal;
      // (IG.1-2: a stock instrument there plays the notes: its link plays)
      if (r != meta::Reads::Frequency && r != meta::Reads::Phase && (t.device == nullptr || isMetaDevice(*t.device)))
        inactiveIn.push_back(w.id);
    }
    b.commands.push_back(AddWire{w});
    e.wires.push_back(w.id);
  }
  e.devices.push_back(gid);
  e.tracks.push_back(track->id);
  // BR22.C: blocks off the path that read the notes: the group becomes an instrument as a series at the note source
  // does. The notes cables into them become one into its main input and one from its In to each; their cables into
  // the mixer or another block's main input run through its Out. Cables keep their ids (ungroupInCircuit joins them).
  if (series.empty()) {
    auto isPicked = [&](DeviceId id) {
      return std::any_of(picked.begin(), picked.end(), [&](const Device* d) { return d->id == id; });
    };
    std::vector<const Wire*> in, out;
    bool one = true, oneFrom = true, oneTo = true;
    for (const Wire& w : wiresOf(p)) {
      const bool to = !w.toMixer() && !w.toRecordInput() && isPicked(w.to);
      const bool from = !w.fromNoteSource() && !w.fromMixerOut() && isPicked(w.from);
      if (to && w.fromNoteSource() && w.port.empty()) {
        const Device* d = *std::find_if(picked.begin(), picked.end(), [&](const Device* x) { return x->id == w.to; });
        const Track* src = findTrackPtr(p, w.noteSource);
        const bool reads = isGroupDevice(*d) ? w.param == kMainPort : noteReads(*d, w.param.empty() ? chainPortsOf(*d, lib).in : w.param) != meta::Reads::Signal;
        if (src == nullptr || src->kind != TrackKind::Midi || !reads) continue;
        one = one && (in.empty() || in.front()->noteSource == w.noteSource);
        in.push_back(&w);
      } else if (from && !to && w.mainLink() && !w.toRecordInput()) {
        oneFrom = oneFrom && (out.empty() || out.front()->from == w.from);
        oneTo = oneTo && (out.empty() || (out.front()->to == w.to && out.front()->mixer == w.mixer && out.front()->bus == w.bus));
        out.push_back(&w);
      }
    }
    if (!in.empty() && one) {
      auto rewire = [&](const Wire& w, bool source, std::string_view port) {  // `w` with one end on the group
        Wire x = w;
        if (source) x.noteSource = {}, x.from = gid, x.port = std::string(port);
        else x.mixer = {}, x.bus = false, x.to = gid, x.param = std::string(port);
        b.commands.push_back(RemoveWire{w.id});
        b.commands.push_back(AddWire{std::move(x)});
      };
      for (const Wire* w : in) rewire(*w, true, kGroupInPort);
      b.commands.push_back(AddWire{mainLink(ids, endFrom(*in.front()), End{gid, {}})});
      if (!out.empty() && oneFrom) {
        Wire x = mainLink(ids, endFrom(*out.front()), End{gid, {}});
        x.param = std::string(kGroupOutPort);
        for (const Wire* w : out) rewire(*w, true, kMainPort);
        b.commands.push_back(AddWire{std::move(x)});
      } else if (!out.empty() && oneTo) {
        Wire x = *out.front();
        x.id = ids.wire();
        x.from = gid;
        for (const Wire* w : out) rewire(*w, false, kGroupOutPort);
        b.commands.push_back(AddWire{std::move(x)});
      }
      throughModules = true;
    }
  }
  if (throughModules) {  // its voices are its own now (that is what it is grouped for): it must apply, nothing more
    if (Result<std::vector<WireState>> after = statesAfter(snap, e, lib); !after) return std::move(after).error();
    return e;
  }
  // The sound must not change: every wire that played before plays the same way after (a loop through the grouped
  // series keeps its 1-sample delay on the same wire: the chain links are planned first), and the series' new wires
  // carry no delay (an In link at the note source into an input that reads no note signal carries nothing, as the
  // chain gives that input nothing).
  const std::vector<WireState> before = wireStates(p, lib);
  Result<std::vector<WireState>> after = statesAfter(snap, e, lib);
  if (!after) return std::move(after).error();
  for (const WireState& s : *after) {
    const auto old = std::find_if(before.begin(), before.end(), [&](const WireState& x) { return x.id == s.id; });
    if (old == before.end()) {
      const bool quiet = std::find(inactiveIn.begin(), inactiveIn.end(), s.id) != inactiveIn.end();
      if (s.status != (quiet ? WireStatus::Inactive : WireStatus::Lowered))
        return invalid("Group: a feedback loop runs through these devices; grouping would move its 1-sample delay "
                       "(QUESTIONS Q?-TX.groups-a)");
      continue;
    }
    if (old->status == s.status) continue;
    if (old->status == WireStatus::Inactive && s.status == WireStatus::Lowered)
      return invalid("Group: a wire from a switched-off device's output would start to play (inside a group a "
                     "switched-off device passes its signal on); delete that wire or switch the device on first");
    return invalid("Group: a feedback loop runs through these devices; grouping would move its 1-sample delay "
                   "(QUESTIONS Q?-TX.groups-a)");
  }
  return e;
}

namespace {

// The legacy series read-back (groups made before TX.groups-fix1: no chain links): from the one wire into Out back
// along each device's chain input (exactly one wire from In or a member) to In.
Result<std::pair<std::vector<const Device*>, std::vector<const Wire*>>> readSeriesBack(
    const Project& p, const DeviceLibrary& lib, DeviceId group, std::span<const Device* const> members,
    std::span<const Wire* const> intoOut, std::span<const Wire* const> fromIn) {
  auto isMember = [&](DeviceId id) {
    return std::any_of(members.begin(), members.end(), [&](const Device* m) { return m->id == id; });
  };
  auto memberOf = [&](DeviceId id) -> const Device* {
    for (const Device* m : members)
      if (m->id == id) return m;
    return nullptr;
  };
  const WireList& wires = wiresOf(p);
  std::vector<const Device*> series;  // Out first
  std::vector<const Wire*> spine;
  if (intoOut.size() != 1)
    return Error{ErrorCode::InvalidArgument,
                 intoOut.empty() ? "Ungroup: nothing reaches Out (the group passes no audio): wire Out first"
                                 : "Ungroup: several wires reach Out; a chain is one series: keep one",
                 {}};
  const Wire* at = intoOut.front();
  bool reachedIn = false;
  while (true) {
    spine.push_back(at);
    if (at->from == group && at->port == kGroupInPort) {
      reachedIn = true;
      break;
    }
    const Device* d = memberOf(at->from);
    if (d == nullptr || at->fromNoteSource())
      return Error{ErrorCode::InvalidArgument,
                   "Ungroup: the series to Out starts outside the group; it must run from In through the group's devices", {}};
    if (std::find(series.begin(), series.end(), d) != series.end())
      return Error{ErrorCode::InvalidArgument, "Ungroup: the series to Out runs in a loop", {}};
    const ChainPorts c = chainPortsOf(*d, lib);
    if (at->port != c.out)
      return Error{ErrorCode::InvalidArgument,
                   "Ungroup: " + displayName(*d, lib) + " reaches the next device from another output than its main one", {}};
    series.push_back(d);
    if (c.in.empty()) break;  // it takes no chain signal: the head (In feeds nothing)
    const Wire* prev = nullptr;
    size_t count = 0;
    for (const Wire& w : wires)
      if (w.to == d->id && w.param == c.in && (w.fromNoteSource() || w.from == group || isMember(w.from))) {
        prev = &w;
        ++count;
      }
    if (count != 1 || prev->depth())  // MD.1: a chain is Raw links
      return Error{ErrorCode::InvalidArgument,
                   "Ungroup: " + displayName(*d, lib) + "'s input is not reached by exactly one wire from In or a device "
                   "of the group; a chain is one series",
                   {}};
    at = prev;
  }
  for (const Wire* w : fromIn)
    if (std::find(spine.begin(), spine.end(), w) == spine.end())
      return Error{ErrorCode::InvalidArgument,
                   "Ungroup: In also feeds another input; in the chain only the first device hears the signal: delete "
                   "that wire first",
                   {}};
  if (!reachedIn && !fromIn.empty())
    return Error{ErrorCode::InvalidArgument, "Ungroup: In feeds a device off the series; delete that wire first", {}};
  std::reverse(series.begin(), series.end());  // chain order
  return std::pair{std::move(series), std::move(spine)};
}

}  // namespace

EditResult ungroupInCircuit(const Snapshot& snap, IdSource& ids, const DeviceLibrary& lib, DeviceId group) {
  const Project& p = *snap;
  const DeviceLoc l = findDevice(p, group);
  if (!l.track) return notFound("Ungroup: group not found");
  if (!isGroupDevice(*l.device)) return invalid("Ungroup: not a group");
  const Track& track = *l.track;
  const std::vector<const Device*> members = groupMembers(track.devices, group);
  auto isMember = [&](DeviceId id) {
    return std::any_of(members.begin(), members.end(), [&](const Device* m) { return m->id == id; });
  };
  const WireList& wires = wiresOf(p);
  std::vector<const Wire*> intoOut, fromIn, links;
  std::vector<const Wire*> mainIn, mainOut;  // BR22.C: the cables at its own main ports, off the path
  // SW.B2: a nested group in its parent's series (groupInCircuit inside a capsule split the parent's chain links at its
  // edge): the parent's links into its main input and out of its main output join its In / Out links again.
  const bool nested = l.device->group.valid();
  std::vector<const Wire*> outerIn, outerOut;
  for (const Wire& w : wires) {
    if (nested && w.chain && !w.fromNoteSource() && !w.toMixer() && !isMember(w.from) && !isMember(w.to)) {
      if (w.to == group && w.param == kMainPort) {
        outerIn.push_back(&w);
        continue;
      }
      if (w.from == group && w.port == kMainPort) {
        outerOut.push_back(&w);
        continue;
      }
    }
    if (!w.toMixer() && w.to == group && w.mainLink()) mainIn.push_back(&w);
    if (!w.fromNoteSource() && w.from == group && w.mainLink()) mainOut.push_back(&w);
    if (w.to == group && w.param == kGroupOutPort) intoOut.push_back(&w);
    if (w.from == group && w.port == kGroupInPort && !w.fromNoteSource()) fromIn.push_back(&w);
    // (TX.all-free: the group's own main links — its place on the path — go back to the series below.)
    if (w.to == group && w.param != kGroupOutPort && !w.mainLink())
      return invalid("Ungroup: a wire reaches the group's own input; delete it first (after ungrouping there is no group)");
    if (w.from == group && w.port != kGroupInPort && !w.fromNoteSource() && !w.mainLink())
      return invalid("Ungroup: a wire leaves the group's own output; delete it first (after ungrouping there is no group)");
    // TX.groups-fix1: the group's chain links (Ctrl+G's series). GU.2: a link of a nested group's own series (from its In
    // terminal, into its Out terminal) is that group's, not this one's.
    auto memberGroup = [&](DeviceId id) {
      return std::any_of(members.begin(), members.end(), [&](const Device* m) { return m->id == id && isGroupDevice(*m); });
    };
    const bool nestedOwn = (!w.fromNoteSource() && w.port == kGroupInPort && memberGroup(w.from)) ||
                           (!w.toMixer() && w.param == kGroupOutPort && memberGroup(w.to));
    if (w.chain && !w.fromNoteSource() && !nestedOwn &&
        (w.from == group || w.to == group || isMember(w.from) || isMember(w.to)))
      links.push_back(&w);
  }
  // TX.all-free: a group off the main path has no series to give back.
  const MainPath path = mainPath(p, track);
  const int32_t gi = path.indexOf(group);
  const bool onPath = gi >= 0;
  bool joinEnds = false;
  const bool inSeries = nested && !onPath && (!outerIn.empty() || !outerOut.empty());
  if (inSeries) {
    if (outerIn.size() > 1 || outerOut.size() > 1 || fromIn.size() > 1 || intoOut.size() > 1 ||
        std::any_of(fromIn.begin(), fromIn.end(), [](const Wire* w) { return !w->chain; }) ||
        std::any_of(intoOut.begin(), intoOut.end(), [](const Wire* w) { return !w->chain; }))
      return invalid("Ungroup: the group's In / Out carry more than its place in its group's series; delete those wires first");
  } else if (!onPath && !nested && (fromIn.empty() || mainIn.size() == 1) &&
             (intoOut.empty() || (!mainOut.empty() && (intoOut.size() == 1 || mainOut.size() == 1))) &&
             std::none_of(fromIn.begin(), fromIn.end(), [&](const Wire* w) { return w->to == group; }) &&
             std::none_of(intoOut.begin(), intoOut.end(), [&](const Wire* w) { return w->depth(); })) {
    joinEnds = true;  // BR22.C: its In / Out cables are joined to the ones at its main ports (below)
  } else if (!onPath && (!intoOut.empty() || !fromIn.empty())) {
    return invalid("Ungroup: this group is off the main path: delete its In / Out wires first");
  }
  std::vector<const Device*> series;
  std::vector<const Wire*> spine;
  if (onPath && !links.empty()) {
    // TX.groups-fix1: the series is the members its chain links touch, in list order (Ctrl+G keeps every device at its
    // place in the list); those links must be exactly the ones that series makes (seriesLinks), and In / Out must have
    // no other wires (after ungrouping, the path feeds only the first device and only the last one's output goes on).
    for (const Device* m : members)
      if (std::any_of(links.begin(), links.end(), [&](const Wire* w) { return w->from == m->id || w->to == m->id; }))
        series.push_back(m);
    Result<std::vector<Link>> want = seriesLinks(group, series, lib, "Ungroup: ");
    if (!want) return std::move(want).error();
    bool same = want->size() == links.size();
    for (const Link& k : *want)
      same = same && std::count_if(links.begin(), links.end(), [&](const Wire* w) { return k.same(*w); }) == 1;
    if (!same)
      return invalid("Ungroup: the group's series was rewired (its chain links no longer run In → … → Out through its "
                     "devices in their order); a series is one path: restore it or delete the group");
    for (const Wire* w : fromIn)
      if (!w->chain)
        return invalid("Ungroup: In also feeds another input; on the path only the first device hears the signal: "
                       "delete that wire first");
    for (const Wire* w : intoOut)
      if (!w->chain) return invalid("Ungroup: several wires reach Out; a path is one series: keep one");
    spine = links;
  } else if (onPath) {
    auto back = readSeriesBack(p, lib, group, members, intoOut, fromIn);
    if (!back) return std::move(back).error();
    series = std::move(back->first);
    spine = std::move(back->second);
  }
  Edit e = makeEdit("Ungroup");
  Batch& b = batchOf(e);
  for (const Wire* w : spine) b.commands.push_back(RemoveWire{w->id});
  // GU.2: its members go back to the group it sits in (or to none).
  for (const Device* m : members) b.commands.push_back(SetDeviceGroup{m->id, l.device->group});
  b.commands.push_back(RemoveDevice{group});  // (its own path links go with it)
  // TX.all-free: the series back on the path at the group's place, its links with the ids the group kept (groupInCircuit:
  // the link in and out of the group, the chain links between two series devices).
  if (onPath) {
    const Wire* in = findWire(p, path.links[static_cast<size_t>(gi)]);
    const Wire* out = static_cast<size_t>(gi) + 1 < path.links.size() ? findWire(p, path.links[static_cast<size_t>(gi) + 1]) : nullptr;
    End at = endFrom(*in);
    // A pair with no chain link between them takes the ids of the In / Out links, in that order (groupInCircuit).
    std::vector<WireId> spare;
    for (const Wire* s : spine)
      if (!s->fromNoteSource() && s->from == group) spare.push_back(s->id);
    for (const Wire* s : spine)
      if (s->to == group) spare.push_back(s->id);
    size_t nextSpare = 0;
    WireId id = in->id;
    for (size_t k = 0; k < series.size(); ++k) {
      Wire w = mainLink(ids, at, End{series[k]->id, {}});
      if (id.valid()) w.id = id;
      b.commands.push_back(AddWire{w});
      at = End{series[k]->id, {}};
      id = {};
      if (k + 1 < series.size()) {
        for (const Wire* s : spine)
          if (!s->fromNoteSource() && s->from == series[k]->id && s->to == series[k + 1]->id) id = s->id;
        if (!id.valid() && nextSpare < spare.size()) id = spare[nextSpare++];
      }
    }
    if (out != nullptr) {
      Wire w = mainLink(ids, at, endTo(*out));
      w.id = out->id;
      b.commands.push_back(AddWire{w});
    }
  }
  if (inSeries) {  // (after RemoveDevice: the joined links take the outer links' ids)
    auto join = [&](const Wire& outer, const Wire& from, const Wire& to) {
      Wire w = chainWire(ids, Link{from.from, from.port, to.to, to.param});
      w.id = outer.id;
      b.commands.push_back(AddWire{w});
    };
    if (outerIn.size() == 1 && fromIn.size() == 1) join(*outerIn.front(), *outerIn.front(), *fromIn.front());
    if (outerOut.size() == 1 && intoOut.size() == 1) join(*outerOut.front(), *intoOut.front(), *outerOut.front());
  }
  if (joinEnds) {  // (after RemoveDevice, which takes the group's own cables: the joined ones keep their ids)
    for (const Wire* w : fromIn) {
      Wire x = *w;
      x.chain = false;
      x.from = mainIn.front()->from, x.noteSource = mainIn.front()->noteSource, x.port = mainIn.front()->port, x.tap = mainIn.front()->tap;
      if (!hasEnds(p, x)) b.commands.push_back(AddWire{std::move(x)});
    }
    const bool fan = intoOut.size() == 1;  // one block out to several, else several into one
    for (const Wire* o : intoOut)
      for (const Wire* m : mainOut) {
        Wire x = *m;
        x.id = fan ? m->id : o->id;
        x.from = o->from, x.noteSource = o->noteSource, x.port = o->port;
        if (!hasEnds(p, x)) b.commands.push_back(AddWire{std::move(x)});
      }
  }
  for (const Device* m : members) e.devices.push_back(m->id);
  e.tracks.push_back(track.id);
  if (inSeries)
    if (std::optional<Error> why = soundChanged(snap, e, lib, "Ungroup")) return std::move(*why);
  return e;
}

}  // namespace pq::doc::ops
