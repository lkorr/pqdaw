// Device edit builders (T4.1): pq/document/edit_ops.h, "Devices".
#include <algorithm>
#include <cmath>
#include <optional>
#include <tuple>
#include <unordered_map>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/wire_depth.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/audio_in.h"
#include "pq/document/devices.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/note_devices.h"
#include "pq/document/wire_types.h"
#include "pq/meta/registry.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

// A track's device list: its devices and whether it may hold an instrument.
struct ListView {
  const std::vector<DevicePtr>* devices = nullptr;
  bool instrumentAllowed = false;  // a MIDI track
  TrackId track;
};
Result<ListView> listOf(const Project& p, TrackId track) {
  ListView v;
  const Track* t = findTrackPtr(p, track);
  if (!t) return notFound("track not found");
  v.devices = &t->devices;
  v.instrumentAllowed = t->kind == TrackKind::Midi;
  v.track = track;
  return v;
}

// TX.all-free: a new block `dev` (already added to `track`) onto its main path at `slot`. IG.1-2: on a MIDI track headed
// by its instrument group, a meta module where the instrument is (slot 0), or appended while the group is all the path
// holds, builds the instrument: it goes INTO the group at the end of its series (into what reached Out; it now feeds
// Out); anything else at slot 0 goes after the group.
Status placeOnPath(Steps& k, IdSource& ids, TrackId track, DeviceId dev, bool meta, uint32_t slot) {
  const Track* t = findTrackPtr(k.doc(), track);
  if (t == nullptr) return notFound("track not found");
  const MainPath path = mainPath(k.doc(), *t);
  // AP.2: the instrument is the first block after the notes link's note devices (note_devices.h noteRun); a slot
  // inside that run is its end (splice's rule).
  const uint32_t run = noteRun(path);
  if (slot != kAppend && slot < run) slot = run;
  const Device* head = path.blocks.size() > run ? path.blocks[run] : nullptr;
  if (head == nullptr || !isGroupDevice(*head) || t->kind != TrackKind::Midi) return splice(k, ids, track, dev, slot);
  const bool intoGroup = meta && (slot == run || (slot >= path.blocks.size() && path.blocks.size() == run + 1));
  if (!intoGroup) return splice(k, ids, track, dev, slot == run ? run + 1 : slot);
  const DeviceId g = head->id;
  PQ_DOC_TRY(k.add(SetDeviceGroup{dev, g}));
  // (its ports by name, as Ctrl+G's series names them: ungroup reads the series back)
  std::string chainIn, firstOut;
  if (const DeviceLoc dl = findDevice(k.doc(), dev); dl.device != nullptr)
    if (const meta::Type* ty = meta::findType(metaDeviceType(*dl.device))) {
      if (const int32_t ci = metaChainInput(*dl.device, *ty); ci >= 0) chainIn = std::string(ty->inputs[static_cast<size_t>(ci)].name);
      if (!ty->outputs.empty()) firstOut = std::string(ty->outputs.front().name);
    }
  std::optional<Wire> last;
  for (const Wire& w : wiresOf(k.doc()))
    if (!w.toMixer() && w.to == g && w.param == kGroupOutPort) last = w;
  Wire in;
  in.id = ids.wire();
  in.chain = true;
  in.to = dev;
  in.param = chainIn;
  if (last) {
    PQ_DOC_TRY(k.add(RemoveWire{last->id}));
    in.from = last->from;
    in.noteSource = last->noteSource;
    in.port = last->port;
  } else {
    in.from = g;
    in.port = std::string(kGroupInPort);
  }
  PQ_DOC_TRY(k.add(AddWire{in}));
  Wire out;
  out.id = ids.wire();
  out.chain = true;
  out.from = dev;
  out.port = firstOut;
  out.to = g;
  out.param = std::string(kGroupOutPort);
  PQ_DOC_TRY(k.add(AddWire{out}));
  return ok();
}

}  // namespace

DevicePtr cloneDevice(const Device& d, IdSource& ids, std::vector<std::pair<DeviceId, DeviceId>>* remapOut) {
  auto c = std::make_shared<Device>(d);
  c->id = ids.device();
  if (remapOut != nullptr) remapOut->emplace_back(d.id, c->id);
  return c;
}

EditResult addDevice(const Project& p, IdSource& ids, TrackId track, std::string patch, DeviceKind kind, uint32_t index) {
  if (patch == kAudioEffectRack || patch == kInstrumentRack)  // GU.9: a rack is a group of chain groups
    return addRack(p, ids, track, patch == kInstrumentRack, index);
  if (patch.starts_with(kModuleItemPrefix)) {  // GU.11: a built-in module (its group preset) onto the path
    const ModuleInfo* m = findModule(std::string_view(patch).substr(kModuleItemPrefix.size()));
    if (m == nullptr) return invalid("no module '" + patch + "'");
    const Track* t = findTrackPtr(p, track);
    if (t == nullptr) return notFound("track not found");
    if (m->instrument && t->kind != TrackKind::Midi) return invalid("instruments go on MIDI tracks");
    EditResult pasted = pasteBlocks(p, ids, track, moduleBlocks(m->kind));
    if (!pasted || index == kOffPath) return pasted;
    const DeviceId g = pasted->devices.front();
    Steps k(p);
    PQ_DOC_TRY(k.add(pasted));
    if (m->instrument) {
      // An instrument takes the notes: it replaces the instrument group heading the path (Live: a new instrument
      // replaces the old one; its blocks go with it).
      // AP.2: the instrument group heading the path after its note devices (they stay: they feed the new one).
      const MainPath path = mainPath(k.doc(), *findTrackPtr(k.doc(), track));
      const uint32_t run = noteRun(path);
      if (path.blocks.size() > run && isGroupDevice(*path.blocks[run]) && path.blocks[run]->id != g) {
        const DeviceId gone = path.blocks[run]->id;
        PQ_DOC_TRY(detach(k, ids, nullptr, gone));
        PQ_DOC_TRY(k.add(RemoveDevice{gone}));
      }
      PQ_DOC_TRY(splice(k, ids, track, g, 0));
      // DR.4 (ModuleInfo::noteDevice): the preset's note device before it, unless the notes link has one of the type.
      if (!m->noteDevice.empty()) {
        const std::string note = noteDevicePatch(m->noteDevice);
        const Track* now = findTrackPtr(k.doc(), track);
        const bool has = now != nullptr && std::any_of(now->devices.begin(), now->devices.end(), [&](const DevicePtr& d) { return d->patch == note; });
        if (!has && isNoteDevicePatch(note)) PQ_DOC_TRY(k.add(addDevice(k.doc(), ids, track, note, DeviceKind::AudioEffect, kAppend)));
      }
    } else {
      PQ_DOC_TRY(placeOnPath(k, ids, track, g, false, index));
    }
    Edit e = std::move(*pasted);
    batchOf(e).label = m->instrument ? "Add Instrument" : "Add Device";
    batchOf(e).commands = std::move(k.commands);
    return e;
  }
  Result<ListView> l = listOf(p, track);
  if (!l) return std::move(l).error();
  if (patch.empty()) return invalid("no device patch");
  // AP.2 (note_devices.h): a note device goes on the notes link — after the stages already there (kAppend), or at a
  // slot inside that run (splice clamps it there) — on a MIDI track only.
  const bool note = isNoteDevicePatch(patch);
  if (note && !l->instrumentAllowed) return invalid("a note device goes on a MIDI track (no notes reach it elsewhere)");
  if (note) kind = DeviceKind::AudioEffect;
  Edit e = makeEdit(note ? "Add Note Effect" : "Add Device");
  // TX.all-free: a track's block, spliced into its main path at slot `index` (kOffPath: unwired).
  if (kind == DeviceKind::Instrument && !l->instrumentAllowed) return invalid("instruments go on MIDI tracks");
  DevicePtr d = makeDevice(ids.device(), std::move(patch), kind);
  const DeviceId id = d->id;
  e.devices.push_back(id);
  e.tracks.push_back(l->track);
  Steps k(p);
  PQ_DOC_TRY(k.add(AddDevice{l->track, std::move(d), kAppend}));
  if (index != kOffPath) {
    if (note) PQ_DOC_TRY(splice(k, ids, l->track, id, index));
    else PQ_DOC_TRY(placeOnPath(k, ids, l->track, id, false, index));
  }
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult addPluginDevice(const Project& p, IdSource& ids, TrackId track, PluginRef ref, bool instrument, uint32_t index) {
  Result<ListView> l = listOf(p, track);
  if (!l) return std::move(l).error();
  if (instrument && !l->instrumentAllowed) return invalid("instruments go on MIDI tracks");
  if (instrument && ref.noteIn == 0) return invalid("'" + ref.name + "' takes no notes: it is not an instrument");
  Edit e = makeEdit(instrument ? "Add Instrument" : "Add Device");
  const std::string name = ref.name;
  Device dev = makePluginDevice(std::move(ref), instrument);
  dev.id = ids.device();
  const DeviceId id = dev.id;
  e.devices.push_back(id);
  e.tracks.push_back(l->track);
  Steps k(p);
  PQ_DOC_TRY(k.add(AddDevice{l->track, std::make_shared<const Device>(std::move(dev)), kAppend}));
  if (instrument) {
    const MainPath path = mainPath(k.doc(), *findTrackPtr(k.doc(), l->track));
    const uint32_t run = noteRun(path);
    if (path.blocks.size() > run && path.blocks[run]->id != id &&
        (isGroupDevice(*path.blocks[run]) || path.blocks[run]->kind == DeviceKind::Instrument)) {
      const DeviceId gone = path.blocks[run]->id;
      PQ_DOC_TRY(detach(k, ids, nullptr, gone));
      PQ_DOC_TRY(k.add(RemoveDevice{gone}));
    }
    PQ_DOC_TRY(splice(k, ids, l->track, id, 0));
  } else if (index != kOffPath) {
    PQ_DOC_TRY(placeOnPath(k, ids, l->track, id, false, index));
  }
  batchOf(e).commands = std::move(k.commands);
  (void)name;
  return e;
}

// TMM.3.
Result<DeviceKind> metaDeviceKindAt(const Project& p, const meta::Type& t, TrackId track, uint32_t index) {
  Result<ListView> l = listOf(p, track);
  if (!l) return std::move(l).error();
  // TX.all-free: on a track the kind of a meta device means nothing (its cables decide): an audio effect.
  (void)t;
  (void)index;
  return DeviceKind::AudioEffect;
}

EditResult addMetaDevice(const Project& p, IdSource& ids, TrackId track, std::string_view type, uint32_t index) {
  const meta::Type* t = meta::findType(type);
  if (t == nullptr) return invalid("unknown meta module type '" + std::string(type) + "'");
  Result<ListView> l = listOf(p, track);
  if (!l) return std::move(l).error();
  Edit e = makeEdit("Add Device");
  // What reaches its main input there: its track's main path's blocks up to the slot.
  const Track* tr = findTrackPtr(p, l->track);
  const MainPath path = mainPath(p, *tr);
  std::vector<DevicePtr> before = flowOrder(*tr, path);
  before.resize(path.blocks.size());
  const uint32_t at = index == kOffPath ? 0 : std::min<uint32_t>(index, static_cast<uint32_t>(path.blocks.size()));
  const DeviceKind kind = DeviceKind::AudioEffect;
  auto d = std::make_shared<Device>(*makeDevice(ids.device(), std::string(kMetaDevicePrefix) + std::string(t->id), kind));
  d->meta = std::make_shared<const MetaMap>(MetaMap{MetaEntry{"", defaultMetaInstance(*t)}});
  // TMM.8 (docs/plans/MM.md): a Wavetable that receives audio starts in Shape mode (a waveshaper); one that receives the
  // note's phase or a voice signal (after a Phase accumulator: TMM.10) reads it as a phase in Phase mode. (Off the path:
  // as at its start.)
  if (chainSignalAt(before, l->instrumentAllowed, at) == ChainSignal::Audio && t->id == "wavetable" &&
      t->settingIndex("mode") >= 0)
    d->settings.push_back(DeviceValue{"mode", 1.0});
  const DeviceId id = d->id;
  e.devices.push_back(id);
  e.tracks.push_back(l->track);
  Steps k(p);
  PQ_DOC_TRY(k.add(AddDevice{l->track, std::move(d), kAppend}));
  if (index != kOffPath) PQ_DOC_TRY(placeOnPath(k, ids, l->track, id, true, index));
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult deleteDevices(const Project& p, std::span<const DeviceId> devices) {
  Edit e = makeEdit(devices.size() == 1 ? "Delete Device" : "Delete Devices");
  std::vector<DeviceId> seen;
  for (const DeviceId id : devices) {
    if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
    if (!findDevice(p, id).track) return notFound("device not found");
    seen.push_back(id);
  }
  // GU.10: a block inside another listed group goes with that group (RemoveDevice of a group removes what is inside it),
  // so listing a whole track's blocks — a group preset's group and its members — deletes each once.
  for (const DeviceId id : seen) {
    const DeviceLoc d = findDevice(p, id);
    const bool inside = std::any_of(seen.begin(), seen.end(), [&](DeviceId g) {
      return g != id && groupContains(d.track->devices, g, id);
    });
    if (!inside) batchOf(e).commands.push_back(RemoveDevice{id});
  }
  return e;
}

EditResult moveDevice(const Project& p, DeviceId device, TrackId toTrack, uint32_t index) {
  const DeviceLoc d = findDevice(p, device);
  if (!d.track) return notFound("device not found");
  Edit e = makeEdit("Move Device");
  e.devices.push_back(device);
  const Track* to = toTrack.valid() ? findTrackPtr(p, toTrack) : d.track;
  if (!to) return notFound("track not found");
  // A no-op move gives an empty batch (no history entry).
  if (to == d.track) {
    const auto after = std::min<uint32_t>(index, static_cast<uint32_t>(d.track->devices.size() - 1));
    if (after == d.index) return e;
  }
  batchOf(e).commands.push_back(MoveDevice{device, to->id, index});
  return e;
}

EditResult setDevicesActive(const Project& p, std::span<const DeviceId> devices, bool active) {
  Edit e = makeEdit(active ? "Activate Device" : "Deactivate Device");
  for (const DeviceId id : devices) {
    const DeviceLoc d = findDevice(p, id);
    if (!d.track) return notFound("device not found");
    e.devices.push_back(id);
    if (d.device->active != active) batchOf(e).commands.push_back(SetDeviceActive{id, active});
  }
  return e;
}

EditResult toggleDevicesActive(const Project& p, std::span<const DeviceId> devices) {
  bool anyActive = false;
  for (const DeviceId id : devices) {
    const DeviceLoc d = findDevice(p, id);
    if (!d.track) return notFound("device not found");
    anyActive = anyActive || d.device->active;
  }
  return setDevicesActive(p, devices, !anyActive);
}

namespace {
// TX.groups (model.h "Groups"): a copy of device `src` for a paste or a duplicate. A copied member is no member (its
// group is not copied with it): a free device. A copied group brings copies of its members (from `p`, appended to the
// destination list after it) and of the wires among them and its terminals — the group as it is, one step.
DevicePtr copyForPaste(const Project& p, IdSource& ids, const Device& src, TrackId track,
                       std::vector<Command>& after) {
  DevicePtr d = cloneDevice(src, ids);
  if (d->group.valid()) {
    auto x = std::make_shared<Device>(*d);
    x->group = {};
    d = std::move(x);
  }
  if (!isGroupDevice(src)) return d;
  const DeviceLoc g = findDevice(p, src.id);
  if (g.track == nullptr) return d;  // the group is gone: an empty one
  // GU.2: its contents at any depth and the wires among them (and its terminals) — the group's block set, the copy's
  // own group `d` standing for the source group.
  const DeviceId one[1] = {src.id};
  Result<BlockSet> set = copyBlocks(p, one);
  if (!set) return d;
  std::vector<std::pair<DeviceId, DeviceId>> remap;
  BlockSet fresh = remapBlocks(*set, ids, &remap);
  // remapBlocks gave the group a copy of its own: `d` (the copy the caller places) stands for it instead.
  DeviceId tmp;
  for (const auto& [from, to] : remap)
    if (from == src.id) tmp = to;
  std::erase_if(fresh.devices, [&](const DevicePtr& m) { return m->id == tmp; });
  for (DevicePtr& m : fresh.devices)
    if (m->group == tmp) {
      auto c = std::make_shared<Device>(*m);
      c->group = d->id;
      m = std::move(c);
    }
  for (Wire& w : fresh.wires) {
    if (!w.fromNoteSource() && w.from == tmp) w.from = d->id;
    if (!w.toMixer() && w.to == tmp) w.to = d->id;
  }
  // DU.1: Edit::devices holds the copies the caller places (the view selects them), not the members inside them:
  // a selection of a group's hidden members made the next Ctrl+D copy them out of their groups.
  for (DevicePtr& m : fresh.devices) after.push_back(AddDevice{track, std::move(m), kAppend});
  for (Wire& w : fresh.wires) after.push_back(AddWire{std::move(w)});
  return d;
}
}  // namespace

EditResult pasteDevices(const Project& p, IdSource& ids, TrackId track, std::span<const DevicePtr> devices,
                        uint32_t index) {
  Result<ListView> l = listOf(p, track);
  if (!l) return std::move(l).error();
  Edit e = makeEdit(devices.size() == 1 ? "Paste Device" : "Paste Devices");
  e.tracks.push_back(l->track);
  std::vector<Command> after;  // TX.groups: a pasted group's members and wires, after the devices
  // TX.all-free: a track's blocks, spliced into its main path from slot `index` on, in order (kOffPath: unwired).
  Steps k(p);
  uint32_t slot = index;
  for (const DevicePtr& src : devices) {
    if (!src) continue;
    DevicePtr d = copyForPaste(p, ids, *src, l->track, after);
    const DeviceId id = d->id;
    const bool meta = isMetaDevice(*d);
    e.devices.push_back(id);
    if (d->kind == DeviceKind::Instrument && !l->instrumentAllowed) return invalid("instruments go on MIDI tracks");
    PQ_DOC_TRY(k.add(AddDevice{l->track, std::move(d), kAppend}));
    if (index == kOffPath) continue;
    PQ_DOC_TRY(placeOnPath(k, ids, l->track, id, meta, slot));
    // The next one goes after it.
    const MainPath path = mainPath(k.doc(), *findTrackPtr(k.doc(), l->track));
    if (const int32_t i = path.indexOf(id); i >= 0) slot = static_cast<uint32_t>(i) + 1;
  }
  PQ_DOC_TRY(k.addAll(after));  // (FD.8: a pasted group's inside in one pass)
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult duplicateDevices(const Project& p, IdSource& ids, std::span<const DeviceId> devices) {
  Edit e = makeEdit(devices.size() == 1 ? "Duplicate Device" : "Duplicate Devices");
  // Per list, in its order: the copies go right after the last selected device of that list (TX.all-free: on a track,
  // right after the last selected block on its main path; blocks off the path are copied off it).
  struct Pick {
    const std::vector<DevicePtr>* list;
    TrackId track;
    uint32_t index;  // in the list (a track: its place on the main path, kOffPath off it)
    const Device* device;
  };
  std::vector<Pick> picks;
  for (const DeviceId id : devices) {
    const DeviceLoc d = findDevice(p, id);
    if (!d.track) return notFound("device not found");
    if (d.device->kind == DeviceKind::Instrument) continue;  // one instrument per list
    const std::vector<DevicePtr>* list = &d.list();
    const int32_t i = mainPath(p, *d.track).indexOf(id);
    const uint32_t index = i >= 0 ? static_cast<uint32_t>(i) : kOffPath;
    if (std::none_of(picks.begin(), picks.end(), [&](const Pick& k) { return k.device == d.device; }))
      picks.push_back(Pick{list, d.track->id, index, d.device});
  }
  std::stable_sort(picks.begin(), picks.end(), [](const Pick& a, const Pick& b) {
    if (a.track != b.track) return a.track < b.track;
    return a.list != b.list ? std::less<>()(a.list, b.list) : a.index < b.index;
  });
  Steps k(p);
  for (size_t i = 0; i < picks.size();) {
    size_t j = i;
    while (j < picks.size() && picks[j].list == picks[i].list) ++j;
    std::vector<Command> after;  // TX.groups: a duplicated group's members and wires
    {
      // The path's copies after the last selected block on it, in path order; the others off the path.
      uint32_t last = 0;
      bool any = false;
      for (size_t q = i; q < j; ++q)
        if (picks[q].index != kOffPath) {
          last = std::max(last, picks[q].index);
          any = true;
        }
      uint32_t slot = last + 1;
      for (size_t q = i; q < j; ++q) {
        DevicePtr d = copyForPaste(p, ids, *picks[q].device, picks[i].track, after);
        const DeviceId id = d->id;
        e.devices.push_back(id);
        PQ_DOC_TRY(k.add(AddDevice{picks[i].track, std::move(d), kAppend}));
        if (!any || picks[q].index == kOffPath) continue;
        PQ_DOC_TRY(splice(k, ids, picks[i].track, id, slot++));
      }
    }
    PQ_DOC_TRY(k.addAll(after));
    i = j;
  }
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult setDeviceParam(const Project& p, DeviceId device, std::string param, std::optional<double> value) {
  const DeviceLoc l = findDevice(p, device);
  if (!l.track) return notFound("device not found");
  // TX.reset-default: back to the default is a value block's own default position where it has one.
  if (!value && isValueDevice(*l.device) && param == kValueParam) value = l.device->defaultPosition;
  PQ_DOC_TRY(checkDeviceValue(param, value));
  Edit e = makeEdit("Device Parameter");
  e.devices.push_back(device);
  batchOf(e).commands.push_back(SetDeviceParam{device, std::move(param), value});
  return e;
}

EditResult addGroupMix(const Project& p, IdSource& ids, DeviceId group, double position) {
  const DeviceLoc l = findDevice(p, group);
  if (l.device == nullptr) return notFound("Mix: group not found");
  if (!isGroupDevice(*l.device)) return invalid("Mix: only a group has one");
  if (groupMixBlockOf(*l.track, group) != nullptr) return invalid("Mix: the group has its Mix block already");
  Edit e = makeEdit("Mix");
  auto d = std::make_shared<Device>(*makeGroupMixBlock(ids.device(), group, 1.0));
  d->params.front().value = std::clamp(position, 0.0, 1.0);
  e.devices.push_back(d->id);
  e.tracks.push_back(l.track->id);
  batchOf(e).commands.push_back(AddDevice{l.track->id, std::move(d), kAppend});
  return e;
}

EditResult setGroupMix(const Project& p, IdSource& ids, DeviceId group, double position) {
  const DeviceLoc l = findDevice(p, group);
  const Device* mix = l.track != nullptr ? groupMixBlockOf(*l.track, group) : nullptr;
  if (mix != nullptr) return setDeviceParam(p, mix->id, std::string(kValueParam), std::clamp(position, 0.0, 1.0));
  if (l.device != nullptr && isGroupDevice(*l.device) && position >= 1.0) return makeEdit("Mix");
  return addGroupMix(p, ids, group, position);
}

EditResult setDeviceSetting(const Project& p, DeviceId device, std::string setting, std::optional<double> value) {
  if (!findDevice(p, device).track) return notFound("device not found");
  PQ_DOC_TRY(checkDeviceValue(setting, value));
  Edit e = makeEdit("Device Setting");
  e.devices.push_back(device);
  batchOf(e).commands.push_back(SetDeviceSetting{device, std::move(setting), value});
  return e;
}

EditResult renameDevice(const Project& p, DeviceId device, std::string name) {
  const DeviceLoc l = findDevice(p, device);
  if (!l.track) return notFound("device not found");
  Edit e = makeEdit("Rename Device");
  e.devices.push_back(device);
  if (l.device->name != name) batchOf(e).commands.push_back(RenameDevice{device, std::move(name)});
  return e;
}

namespace {
// GU.1: the declaration of `device`'s param `param` in the patch it plays (null: none).
const graph::ParamDecl* declOf(const DeviceLibrary& lib, const Device& d, std::string_view param) {
  const graph::Patch* callee = lib.patchOf(d);
  return callee != nullptr ? findAnyParamDecl(*callee, param) : nullptr;
}
}  // namespace

EditResult setParamCurve(const Project& p, const DeviceLibrary& lib, DeviceId device, std::string param,
                         std::optional<dsp::Curve> curve) {  // GU.1
  const DeviceLoc l = findDevice(p, device);
  if (!l.track) return notFound("device not found");
  if (isGroupDevice(*l.device)) return invalid("a group has no knobs");
  if (param.empty()) return invalid("no param");
  // AP.2 (QUESTIONS Q?-AP.2-b): a note device's stage reads its knobs on their declared line.
  if (isNoteDevice(*l.device) && curve) return invalid("a note device's knobs keep their declared curves");
  if (isPluginDevice(*l.device) && curve) return invalid("a plugin's knobs have no curves of their own");  // AQ.4
  const graph::ParamDecl* decl = declOf(lib, *l.device, param);
  if (decl == nullptr) return notFound("the device has no param '" + param + "'");
  if (curve && !dsp::validCurve(*curve)) return invalid("not a valid curve");
  const dsp::Curve declared = declaredCurve(*decl);
  if (curve && *curve == declared) curve.reset();
  const dsp::Curve before = controlCurve(*l.device, param, *decl);
  const dsp::Curve after = curve ? *curve : declared;
  Edit e = makeEdit("Knob Curve");
  e.devices.push_back(device);
  e.tracks.push_back(l.track->id);
  const dsp::Curve* stored = l.device->curve(param);
  const bool structural = dsp::curveClass(before) != dsp::curveClass(after);
  if (stored == nullptr ? curve.has_value() : !(curve && *stored == *curve))
    batchOf(e).commands.push_back(SetParamCurve{device, std::move(param), std::move(curve), structural});
  return e;
}

EditResult setParamCurvePreset(const Project& p, const DeviceLibrary& lib, DeviceId device, std::string param,
                               dsp::CurvePreset preset) {
  const DeviceLoc l = findDevice(p, device);
  if (!l.track) return notFound("device not found");
  const graph::ParamDecl* decl = declOf(lib, *l.device, param);
  if (decl == nullptr) return setParamCurve(p, lib, device, std::move(param), std::nullopt);  // its refusal
  return setParamCurve(p, lib, device, std::move(param), curveWithPreset(declaredCurve(*decl), preset));
}

EditResult setDeviceParamValue(const Project& p, const DeviceLibrary& lib, DeviceId device, std::string param, double value) {
  const DeviceLoc l = findDevice(p, device);
  if (!l.track) return notFound("device not found");
  const graph::ParamDecl* decl = declOf(lib, *l.device, param);
  if (decl == nullptr) return notFound("the device has no param '" + param + "'");
  const double now = paramPosition(*l.device, param, *decl);
  const double pos = dsp::curvePosition(controlCurve(*l.device, param, *decl), value, now);
  return setDeviceParam(p, device, std::move(param), pos);
}

// ---- Modulation wires (T4.7) --------------------------------------------------------------------------------------

namespace {
// The "Add Wire" edit of `w` (its ends, law and polarity set; the source checked by the caller): a fresh id; a Depth
// wire's amount clamped (MD.1). AR.1: refused by the notes rule (wire_types.h notesWireClash); a cable that completes a way through
// note devices takes the parallel cable out in the same batch (below).
EditResult addWire(const Project& p, IdSource& ids, Wire w, double amount) {
  if (w.toMixer()) {  // TX.all-free: a track's mixer input
    if (findTrackPtr(p, w.mixer) == nullptr) return notFound("wire target track not found");
  } else if (!findDevice(p, w.to).track) {
    return notFound("wire target device not found");
  }
  // AR.1: a cable on a port DECLARED Notes — its main ends as kMainPort (what the dissolve and the main path read).
  const Device* from = w.fromNoteSource() ? nullptr : findDevice(p, w.from).device;
  const Device* to = w.toMixer() ? nullptr : findDevice(p, w.to).device;
  const bool notesPort = (from != nullptr && declaredMainSignals(*from).out == ChainSignal::Notes) ||
                         (to != nullptr && declaredMainSignals(*to).in == ChainSignal::Notes);
  if (notesPort) w = canonicalWire(p, std::move(w), nullptr);
  for (const Wire& x : wiresOf(p))
    if (x.sameEnds(w)) return invalid("these two ports are already wired");
  // AR.1 (wire_types.h): the notes rule — a cable edit never joins a notes port to anything else.
  if (const WireClash c = notesWireClash(p, w); c != WireClash::None) return invalid(std::string(wireClashText(c)));
  w.id = ids.wire();
  w.amount = !w.depth() ? 1.0 : std::isfinite(amount) ? std::clamp(amount, -1.0, 1.0) : kDefaultWireAmount;
  if (!w.depth()) w.bipolar = false;
  PQ_DOC_TRY(checkWire(w));
  // AR.1 (note_devices.h "the cables"): a cable on a notes port may complete a way from the notes through note devices
  // into an input: the direct cable between those two ends goes in the same edit (the track's one note stream runs
  // through the stages; left in, the older direct cable would be the main path and the stages would play nothing).
  const WireId added = w.id;
  Edit e = makeEdit("Add Wire");
  e.wires.push_back(added);
  // FD.3 (modules.h "Spread", N on connect): a cable from a Spread's output takes the lane count of the lane cable its
  // signal meets, when the document can tell (lanes.h laneWidthAhead: what the target's signal joins, read before the
  // cable is in).
  // SL.1: and its kind (N stereo lanes: the Spread gives each lane's value to both of its channels).
  std::optional<LaneShape> adopt;
  if (from != nullptr && !w.toMixer() && isGroupDevice(*from) && w.port != kGroupInPort)
    if (const std::optional<SpreadInfo> spread = spreadInfo(p, from->id)) {
      const LaneShape n = laneShapeAhead(p, w.to, w.param);
      if (laneShapeValid(n.lanes, n.stereo) && (n.lanes != spread->lanes || n.stereo != spread->stereo)) adopt = n;
    }
  const DeviceId source = w.from;
  batchOf(e).commands.push_back(AddWire{std::move(w)});
  if (adopt) {
    Steps k(p);
    PQ_DOC_TRY(k.add(batchOf(e).commands.front()));
    SpreadChange c;
    c.lanes = adopt->lanes;
    c.stereo = adopt->stereo;
    EditResult set = setSpread(k.doc(), ids, source, c);
    if (!set) return set.error();
    for (Command& cmd : batchOf(*set).commands) batchOf(e).commands.push_back(std::move(cmd));
    return e;
  }
  if (!notesPort) return e;
  Steps k(p);
  PQ_DOC_TRY(k.add(batchOf(e).commands.front()));
  const NoteDissolve d = dissolveNoteDevices(k.doc());
  if (!d.any || !d.wires) return e;
  const WireList& now = wiresOf(k.doc());
  // Whether the new cable is a stretch of the joined wire `was` became: back from it through the note devices, each
  // by the oldest wire into its main input (the dissolve's choice).
  auto through = [&](const Wire& was) {
    const Wire* at = &was;
    for (size_t guard = 0; guard <= now.size(); ++guard) {
      if (at->id == added) return true;
      const Device* dv = at->fromNoteSource() ? nullptr : findDevice(k.doc(), at->from).device;
      if (dv == nullptr || !isNoteDevice(*dv)) return false;
      const Wire* in = nullptr;
      for (const Wire& x : now)
        if (!x.toMixer() && x.to == dv->id && x.param == kMainPort) {
          in = &x;
          break;
        }
      if (in == nullptr) return false;
      at = in;
    }
    return false;
  };
  for (const Wire& j : *d.wires) {
    const Wire* was = findWire(k.doc(), j.id);
    if (was == nullptr || was->sameEnds(j) || !through(*was)) continue;  // (not joined, or not through the new cable)
    // The other cables that end the same way from the same notes (the direct cable, or the last cable of a way through
    // other note devices): the new way replaces them.
    for (const Wire& x : *d.wires) {
      if (x.id == j.id || !x.sameEnds(j)) continue;
      const Wire* other = findWire(k.doc(), x.id);
      if (other == nullptr || through(*other)) continue;
      const Command gone = RemoveWire{x.id};
      if (k.add(gone).ok()) batchOf(e).commands.push_back(gone);  // (once: a second removal fails on the scratch)
    }
  }
  return e;
}

// MD.1: a Depth wire's polarity: `bipolar`, else its source's natural one (wire_depth.h declaredRange).
void depthLaw(const Project& p, Wire& w, std::optional<bool> bipolar) {
  w.law = WireLaw::Depth;
  w.bipolar = bipolar ? *bipolar : declaredRange(p, w).bipolar();
}

EditResult deviceWire(const Project& p, IdSource& ids, DeviceId from, std::string port, DeviceId to, std::string param,
                      WireLaw law, double amount, std::optional<bool> bipolar = std::nullopt) {
  if (!findDevice(p, from).track) return notFound("wire source device not found");
  Wire w;
  w.from = from;
  w.port = std::move(port);
  w.to = to;
  w.param = std::move(param);
  w.law = law;
  if (law == WireLaw::Depth) depthLaw(p, w, bipolar);
  return addWire(p, ids, std::move(w), amount);
}

EditResult noteWire(const Project& p, IdSource& ids, TrackId track, std::string port, DeviceId to, std::string param,
                    WireLaw law, double amount, std::optional<bool> bipolar = std::nullopt) {
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr) return notFound("wire source track not found");
  if (t->kind != TrackKind::Midi && !port.empty()) return invalid("only a MIDI track has a note source");
  Wire w;
  w.noteSource = track;
  w.port = std::move(port);
  w.to = to;
  w.param = std::move(param);
  w.law = law;
  if (law == WireLaw::Depth) depthLaw(p, w, bipolar);
  return addWire(p, ids, std::move(w), amount);
}
}  // namespace

EditResult connectWire(const Project& p, IdSource& ids, DeviceId from, std::string port, DeviceId to, std::string param) {
  return deviceWire(p, ids, from, std::move(port), to, std::move(param), WireLaw::Raw, 1.0);
}

EditResult connectNoteWire(const Project& p, IdSource& ids, TrackId track, std::string port, DeviceId to, std::string param) {
  return noteWire(p, ids, track, std::move(port), to, std::move(param), WireLaw::Raw, 1.0);
}


EditResult connect(const Project& p, IdSource& ids, Wire ends) {  // TX.all-free
  // RT.1 (audio_in.h): onto an Audio In, the cable REPLACES its source (one step, the same refusals as the menu).
  if (ends.toRecordInput()) return setAudioFrom(p, ids, ends.recordInput, AudioFrom::output(ends));
  if (ends.fromMixerOut()) return invalid("a cable from a mixer's output goes onto an Audio In");
  if (ends.fromNoteSource()) {
    const Track* t = findTrackPtr(p, ends.noteSource);
    if (t == nullptr) return notFound("wire source track not found");
    if (t->kind != TrackKind::Midi && !ends.port.empty()) return invalid("only a MIDI track has a note source");
  } else if (!findDevice(p, ends.from).track) {
    return notFound("wire source device not found");
  }
  ends.chain = false;
  defaultLaw(p, ends);  // MD.1: a Depth cable into a knob, Raw elsewhere
  const double amount = ends.amount;
  // (BR21.G2: a cable onto a sidechain input switches its picker's "on" on in the same command: apply.cpp
  // finishSidechains, which follows every way a cable comes or goes)
  return addWire(p, ids, std::move(ends), amount);
}

EditResult connectDepthWire(const Project& p, IdSource& ids, DeviceId from, std::string port, DeviceId to,
                            std::string param, double amount, std::optional<bool> bipolar) {
  return deviceWire(p, ids, from, std::move(port), to, std::move(param), WireLaw::Depth, amount, bipolar);
}

EditResult connectDepthNoteWire(const Project& p, IdSource& ids, TrackId track, std::string port, DeviceId to,
                                std::string param, double amount, std::optional<bool> bipolar) {
  return noteWire(p, ids, track, std::move(port), to, std::move(param), WireLaw::Depth, amount, bipolar);
}

EditResult deleteWires(const Project& p, std::span<const WireId> wires) {
  Edit e = makeEdit(wires.size() == 1 ? "Delete Wire" : "Delete Wires");
  std::vector<WireId> seen;
  for (const WireId id : wires) {
    if (std::find(seen.begin(), seen.end(), id) != seen.end()) continue;
    if (!findWire(p, id)) return notFound("wire not found");
    seen.push_back(id);
    batchOf(e).commands.push_back(RemoveWire{id});
  }
  return e;
}

EditResult setWireAmount(const Project& p, WireId wire, double amount) {
  const Wire* w = findWire(p, wire);
  if (!w) return notFound("wire not found");
  if (!w->depth()) return invalid("a Raw cable has no depth (scale its signal with a VCA, or make it a Depth cable)");
  if (!std::isfinite(amount)) return invalid("wire amount is not finite");
  Edit e = makeEdit("Wire Amount");
  e.wires.push_back(wire);
  batchOf(e).commands.push_back(SetWireAmount{wire, std::clamp(amount, -1.0, 1.0)});
  return e;
}

EditResult setWirePolarity(const Project& p, WireId wire, bool bipolar) {  // MD.1
  const Wire* w = findWire(p, wire);
  if (!w) return notFound("wire not found");
  if (!w->depth()) return invalid("a Raw cable has no polarity");
  Edit e = makeEdit(bipolar ? "Bipolar Modulation" : "Unipolar Modulation");
  e.wires.push_back(wire);
  if (w->bipolar != bipolar) batchOf(e).commands.push_back(SetWirePolarity{wire, bipolar});
  return e;
}

EditResult setWireLaw(const Project& p, WireId wire, WireLaw law, std::optional<bool> bipolar) {  // MD.1
  const Wire* w = findWire(p, wire);
  if (!w) return notFound("wire not found");
  Edit e = makeEdit(law == WireLaw::Raw ? "Raw Modulation" : "Depth Modulation");
  e.wires.push_back(wire);
  if (w->law == law) return e;
  if (law == WireLaw::Depth && !knobTarget(p, *w)) return invalid("only a cable into a knob has a depth");
  SetWireLaw c{wire, law, 1.0, false};
  if (law == WireLaw::Depth) {
    Wire natural = *w;
    defaultLaw(p, natural);  // (a note's Hz not declared a pitch: depth 0)
    c.amount = natural.amount;
    c.bipolar = bipolar ? *bipolar : natural.bipolar;
  }
  batchOf(e).commands.push_back(c);
  return e;
}

EditResult setWireReducer(const Project& p, WireId wire, WireReducer reducer) {
  if (!findWire(p, wire)) return notFound("wire not found");
  Edit e = makeEdit("Wire Reducer");
  e.wires.push_back(wire);
  batchOf(e).commands.push_back(SetWireReducer{wire, reducer});
  return e;
}

EditResult setGroupPolyphony(const Project& p, DeviceId group, const GroupPolyphony& poly) {
  const DeviceLoc l = findDevice(p, group);
  if (!l.device) return notFound("group not found");
  if (!isGroupDevice(*l.device)) return invalid("only a group has polyphony settings");
  Edit e = makeEdit("Polyphony");
  e.devices.push_back(group);
  Batch& b = batchOf(e);
  b.commands.push_back(SetDeviceSetting{group, std::string(kGroupVoices),
                                        poly.voices == 0 ? std::optional<double>() : std::optional<double>(poly.voices)});
  b.commands.push_back(SetDeviceSetting{group, std::string(kGroupMono), poly.mono ? 1.0 : 0.0});
  b.commands.push_back(SetDeviceSetting{group, std::string(kGroupLegato), poly.legato ? 1.0 : 0.0});
  b.commands.push_back(SetDeviceSetting{group, std::string(kGroupGlide), poly.glide});
  b.commands.push_back(SetDeviceSetting{group, std::string(kGroupSteal), static_cast<double>(poly.steal)});
  return e;
}

EditResult setWireSignal(const Project& p, WireId wire, bool single, WireReducer reducer) {
  if (!findWire(p, wire)) return notFound("wire not found");
  Edit e = makeEdit(single ? "Single-Signal Cable" : "Per-Note Cable");
  e.wires.push_back(wire);
  batchOf(e).commands.push_back(SetWireSignal{wire, single, reducer});
  return e;
}

std::vector<WireId> wiresInto(const Project& p, DeviceId device, std::string_view param) {
  std::vector<WireId> out;
  for (const Wire& w : wiresOf(p))
    if (w.to == device && w.param == param) out.push_back(w.id);
  return out;
}

std::vector<WireId> wiresFrom(const Project& p, DeviceId device, std::string_view port) {
  std::vector<WireId> out;
  for (const Wire& w : wiresOf(p))
    if (w.from == device && w.port == port) out.push_back(w.id);
  return out;
}

}  // namespace pq::doc::ops
