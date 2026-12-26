// T5.11: library items into the project and back (pq/views/browser/library_load.h).

#include "pq/core/file_io.h"
#include "pq/views/browser/library_load.h"

#include <algorithm>
#include <filesystem>
#include <functional>
#include <optional>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/module_presets.h"
#include "pq/document/modules_imager.h"
#include "pq/document/racks.h"
#include "pq/document/meta.h"
#include "pq/document/note_devices.h"
#include "pq/document/plugin_devices.h"
#include "pq/meta/registry.h"
#include "pq/library/index.h"
#include "pq/tuning/scala.h"
#include "pq/ui/overlay.h"
#include "pq/views/browser/library.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/midi_import.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/tunings/tunings_panel.h"

namespace pq::views {

namespace fs = std::filesystem;

namespace {

std::string stemOf(std::string_view path) { return utf8Of(pathFromUtf8(path).stem()); }

bool endsWithFolded(std::string_view s, std::string_view ext) {
  if (s.size() < ext.size()) return false;
  for (size_t i = 0; i < ext.size(); ++i)
    if (library::foldChar(s[s.size() - ext.size() + i]) != library::foldChar(ext[i])) return false;
  return true;
}

Status dispatchEdit(ViewContext& ctx, const doc::ops::EditResult& e) {
  if (!e) return e.error();
  if (e->empty()) return Ok{};
  return ctx.store().dispatch(e->command);
}

// The new device's id in an edit that added one device at `at` (pasteDevices / addDevice / replaceDevice).
Result<doc::DeviceId> firstDevice(ViewContext& ctx, const doc::ops::EditResult& e, const DeviceSlot& at) {
  if (!e) return e.error();
  if (Status s = ctx.store().dispatch(e->command); !s) return std::move(s).error();
  if (at.beside != nullptr) at.beside->insert(at.beside->end(), e->beside.begin(), e->beside.end());
  if (e->devices.empty()) return Error{ErrorCode::Unknown, "no device was added", {}};
  return e->devices.front();
}

// A preset file read.
Result<doc::PresetFile> presetOfFile(std::string_view path) {
  auto text = doc::readTextFile(path);
  if (!text) return std::move(text).error();
  return doc::parsePreset(*text, path);
}

// AQ.7: the name module `key`'s presets go under ("" unknown).
std::string_view moduleNameOf(std::string_view key) noexcept {
  if (key == doc::kDefaultInstrumentKey) return doc::kDefaultInstrumentName;
  const doc::ModuleInfo* m = doc::findModule(key);
  return m != nullptr ? m->name : std::string_view{};
}

// PS.1: the preset at `path` — a file, or one that ships with the program — with the mark of where it came from on its device
// (doc::Device::preset: the title says it, and whether it was changed since). A user's own group and a rack's chains: no slot
// that could show one, no mark of theirs / a rack's name alone.
Result<doc::PresetFile> presetAt(std::string_view path) {
  doc::PresetFile f;
  doc::PresetMark mark;
  if (const doc::FactoryPreset* own = factoryPresetOf(path)) {
    auto blocks = doc::factoryPresetBlocks(*own);
    if (!blocks) return std::move(blocks).error();
    f.name = own->name;
    f.item = std::string(doc::kModuleItemPrefix) + own->module;
    f.device = blocks->devices.front();
    f.blocks = std::move(*blocks);
    mark.name = own->name;
    mark.factory = true;
  } else {
    if (path.starts_with(kFactoryPresetScheme)) return Error{ErrorCode::NotFound, "no such built-in preset: " + std::string(path), {}};
    auto r = presetOfFile(path);
    if (!r) return r;
    f = std::move(*r);
    if (f.groupPreset() && f.item.empty()) return f;
    mark.name = stemOf(path);
  }
  const bool rack = f.item == doc::kAudioEffectRack || f.item == doc::kInstrumentRack;
  if (!rack) mark.content = f.blocks.devices.empty() ? 0 : doc::presetContent(f.blocks.devices, f.blocks.devices.front()->id);
  auto d = std::make_shared<doc::Device>(*f.device);
  d->preset = doc::presetMarkText(mark);
  f.device = d;
  if (!f.blocks.devices.empty()) f.blocks.devices.front() = std::move(d);
  return f;
}

// The mark of a device back at its defaults ("Default": what the list calls them).
void markDefault(doc::BlockSet& blocks) {
  if (blocks.empty()) return;
  auto d = std::make_shared<doc::Device>(*blocks.devices.front());
  d->preset = doc::presetMarkText({"Default", true, doc::presetContent(blocks.devices, d->id)});
  blocks.devices.front() = std::move(d);
}

// The device a preset file holds (its own ids: cloned on load).
Result<doc::DevicePtr> deviceOfFile(std::string_view path) {
  auto f = presetAt(path);
  if (!f) return std::move(f).error();
  return std::move(f->device);
}

// VP.7: the scanned plugin of a "plugin:<format>:<uid>" patch (the app's catalog), or null.
std::optional<doc::PluginRef> catalogPlugin(const ViewContext& ctx, std::string_view patch) {
  const auto catalog = ctx.pluginCatalog();
  for (const doc::PluginRef& r : *catalog)
    if (doc::pluginDevicePatch(r.format, r.uid) == patch) return r;
  return std::nullopt;
}

// VP.7: a plugin device's preset (one device, its state): pasted at the slot, the state handed to its instance.
Result<doc::DeviceId> pastePluginPreset(ViewContext& ctx, doc::DevicePtr d, std::vector<uint8_t> state, DeviceSlot at) {
  auto e = doc::ops::pasteDevices(*ctx.doc(), ctx.store().ids(), at.track, doc::ops::singleDevice(std::move(d)), at.index);
  auto id = firstDevice(ctx, e, at);
  if (id) ctx.seedPluginState(*id, std::move(state));
  return id;
}

}  // namespace

Result<doc::DevicePtr> libraryDeviceOf(std::string_view path) { return deviceOfFile(path); }

Result<doc::BlockSet> libraryBlocksOf(std::string_view path) {
  if (libraryItemOf(path) != LibraryItem::Preset) return doc::BlockSet{};
  auto f = presetAt(path);
  if (!f) return std::move(f).error();
  if (!f->groupPreset()) return doc::BlockSet{};
  return std::move(f->blocks);
}

std::string catalogItemPath(std::string_view patch) { return std::string(kCatalogScheme) + std::string(patch); }

std::string_view catalogPatchOf(std::string_view path) noexcept {
  return path.rfind(kCatalogScheme, 0) == 0 ? path.substr(kCatalogScheme.size()) : std::string_view();
}

std::string factoryPresetPath(const doc::FactoryPreset& f) { return std::string(kFactoryPresetScheme) + f.module + "/" + f.name; }

const doc::FactoryPreset* factoryPresetOf(std::string_view path) noexcept {
  if (!path.starts_with(kFactoryPresetScheme)) return nullptr;
  path.remove_prefix(kFactoryPresetScheme.size());
  const size_t s = path.find('/');
  return s == std::string_view::npos ? nullptr : doc::findFactoryPreset(path.substr(0, s), path.substr(s + 1));
}

LibraryItem libraryItemOf(std::string_view path) noexcept {
  if (path.starts_with(kFactoryPresetScheme)) return LibraryItem::Preset;
  if (!catalogPatchOf(path).empty()) return LibraryItem::CatalogDevice;
  if (endsWithFolded(path, doc::kPresetExtension)) return LibraryItem::Preset;
  if (endsWithFolded(path, doc::kTuningExtension) || endsWithFolded(path, ".scl")) return LibraryItem::Tuning;
  if (endsWithFolded(path, doc::kClipExtension) || isMidiFilePath(path)) return LibraryItem::Clip;  // MF.2: .mid
  return LibraryItem::None;
}

std::vector<const meta::Type*> metaModuleTypes(bool project) {
  std::vector<const meta::Type*> out;
  for (const meta::Type* t : meta::types())
    if (const doc::ModuleInfo* m = doc::moduleOfEngine(t->id); hasFace(*t) && !(m != nullptr && (project || m->instrument)))
      out.push_back(t);  // TMM.10-fix1: every type is a chain device anywhere
  return out;
}

std::string deviceDisplayName(const ViewContext& ctx, std::string_view patch) {
  if (doc::isPluginDevicePatch(patch))  // VP.7: a scanned plugin: its name
    if (std::optional<doc::PluginRef> r = catalogPlugin(ctx, patch)) return r->name;
  if (patch == doc::kAudioEffectRack) return "Audio Effect Rack";  // GU.9: a rack (a group preset made in code)
  if (patch.starts_with(doc::kModuleItemPrefix))  // GU.4: a built-in module
    if (const doc::ModuleInfo* m = doc::findModule(patch.substr(doc::kModuleItemPrefix.size()))) return std::string(m->name);
  if (patch.starts_with(doc::kMetaDevicePrefix))  // TMM.10: a chain meta device: its type's name
    if (const meta::Type* t = meta::findType(patch.substr(doc::kMetaDevicePrefix.size()))) return std::string(t->name);
  if (patch == doc::kInstrumentRack) return "Instrument Rack";
  if (patch.starts_with(doc::kNoteDevicePrefix))  // AP.2: a note device: its type's name
    if (const doc::NoteDeviceType* t = doc::findNoteDeviceType(patch.substr(doc::kNoteDevicePrefix.size()))) return t->name;
  return std::string(patch);
}

std::string deviceDisplayName(const ViewContext& ctx, const doc::Device& d) {
  if (doc::isPluginDevice(d) && d.plugin && !d.plugin->name.empty()) return d.plugin->name;  // VP.7
  return deviceDisplayName(ctx, d.patch);
}

std::vector<std::string> deviceParamNames(const ViewContext& ctx, const doc::Device& d) {
  std::vector<std::string> out;
  const doc::DeviceLibrary* lib = ctx.deviceLibrary();
  if (lib == nullptr) return out;
  if (const doc::DeviceInfo* info = lib->infoOf(d))
    for (const doc::DeviceParamInfo& p : info->params) out.push_back(p.name);
  return out;
}

namespace {
// GU.9: `add` on the track off its path, then into rack chain `at.chain`: one undo step.
Result<doc::DeviceId> intoChain(ViewContext& ctx, DeviceSlot at, const std::function<Result<doc::DeviceId>(DeviceSlot)>& add) {
  doc::DocumentStore& store = ctx.store();
  const bool own = !store.inGesture() && store.beginGesture("Add Device").ok();
  Result<doc::DeviceId> id = add(DeviceSlot{at.track, doc::ops::kOffPath, {}});
  if (id) {
    const doc::ops::EditResult moved = doc::ops::moveIntoChain(*ctx.doc(), store.ids(), *id, at.index, at.chain);
    if (Status st = dispatchEdit(ctx, moved); !st) id = std::move(st).error();
    else if (at.beside != nullptr) at.beside->insert(at.beside->end(), moved->beside.begin(), moved->beside.end());
  }
  if (own) {
    if (id) (void)store.commitGesture();
    else (void)store.cancelGesture();
  }
  return id;
}
}  // namespace

namespace {
// The one of `beside` to speak of (library_load.h besideNote); invalid: none.
doc::DeviceId mainBeside(const ViewContext& ctx, std::span<const doc::DeviceId> beside) {
  for (const doc::DeviceId id : beside)
    if (doc::ops::outputUnwired(*ctx.doc(), id)) return id;
  return beside.empty() ? doc::DeviceId{} : beside.front();
}
}  // namespace

std::string besideNote(const ViewContext& ctx, doc::DeviceId id) {
  const doc::Device* d = ctx.findDevice(id).device;
  if (d == nullptr) return {};
  const doc::WireList& ws = doc::wiresOf(*ctx.doc());
  const bool listens = std::any_of(ws.begin(), ws.end(), [&](const doc::Wire& w) { return w.to == id && w.param.empty(); });
  std::string s = (d->name.empty() ? deviceDisplayName(ctx, *d) : d->name) + " does not pass the sound on: it stands beside the path";
  if (listens) s += " and listens to it";
  if (doc::ops::outputUnwired(*ctx.doc(), id)) s += listens ? ". Drag its output onto a knob" : ". Wire its output onto a knob or into a block";
  return s;
}

std::string besideNote(const ViewContext& ctx, std::span<const doc::DeviceId> beside) { return besideNote(ctx, mainBeside(ctx, beside)); }

bool showBeside(ViewContext& ctx, std::span<const doc::DeviceId> beside) {
  const doc::DeviceId id = mainBeside(ctx, beside);
  if (!id.valid()) return false;
  (void)ctx.showFreeBlock(id);
  ctx.setStatus(besideNote(ctx, id));
  return true;
}

std::string presetItemOf(const ViewContext& ctx, doc::DeviceId device) {
  const doc::Device* d = ctx.findDevice(device).device;
  if (d == nullptr) return {};
  if (const std::optional<doc::RackInfo> r = doc::rackOf(*ctx.doc(), device))
    return std::string(r->instrument ? doc::kInstrumentRack : doc::kAudioEffectRack);
  if (!doc::isGroupDevice(*d)) return d->patch;
  return d->module.empty() ? std::string() : std::string(doc::kModuleItemPrefix) + d->module;
}

bool hasDefaultPreset(const ViewContext& ctx, doc::DeviceId device) {
  const std::string item = presetItemOf(ctx, device);
  if (item.empty() || item == doc::kInstrumentRack || item == doc::kAudioEffectRack) return false;
  if (!item.starts_with(doc::kModuleItemPrefix)) return true;
  const doc::ModuleInfo* m = doc::findModule(std::string_view(item).substr(doc::kModuleItemPrefix.size()));
  return m != nullptr && m->noteDevice.empty();
}

doc::BlockSet newModuleBlocks(ViewContext& ctx, const doc::ModuleInfo& m) {
  if (m.noteDevice.empty())
    if (const auto def = ctx.library().defaultBlocks(m.name, std::string(doc::kModuleItemPrefix) + std::string(m.key))) return *def;
  return doc::moduleBlocks(m.kind);
}

Result<doc::DeviceId> addCatalogDevice(ViewContext& ctx, std::string_view patch, doc::DeviceKind kind, DeviceSlot at) {
  if (at.chain.valid())
    return intoChain(ctx, at, [&](DeviceSlot off) { return addCatalogDevice(ctx, patch, kind, off); });
  const doc::Project& p = *ctx.doc();
  if (doc::isPluginDevicePatch(patch)) {  // VP.7: a scanned plugin (the Device view's + menu's op), its default preset
    std::optional<doc::PluginRef> ref = catalogPlugin(ctx, patch);
    if (!ref) return Error{ErrorCode::NotFound, "the plugin '" + std::string(patch) + "' is not in the plugin scan", {}};
    const bool inst = doc::pluginRefIsInstrument(*ref);
    if (inst)
      if (const doc::Track* t = doc::findTrackPtr(p, at.track); t == nullptr || t->kind != doc::TrackKind::Midi)
        return Error{ErrorCode::InvalidArgument, "instrument plugins go on MIDI tracks", {}};
    if (const std::string def = ctx.library().defaultPresetPath(ref->name); !def.empty() && fs::exists(pathFromUtf8(def)))
      if (auto f = presetOfFile(def); f && f->device && f->device->patch == patch && f->blocks.devices.size() <= 1) {
        if (!inst) return pastePluginPreset(ctx, f->device, std::move(f->pluginState), at);
        // An instrument takes the instrument's place (addPluginDevice), then the default's values (one undo step).
        doc::DocumentStore& store = ctx.store();
        const bool own = !store.inGesture() && store.beginGesture("Add Device").ok();
        auto id = firstDevice(ctx, doc::ops::addPluginDevice(p, store.ids(), at.track, *ref, true, at.index), at);
        if (id) {
          Status st = dispatchEdit(ctx, doc::ops::replaceDevice(*ctx.doc(), store.ids(), *id, *f->device,
                                                                deviceParamNames(ctx, *f->device)));
          if (!st) id = std::move(st).error();
        }
        if (own) {
          if (id) (void)store.commitGesture();
          else (void)store.cancelGesture();
        }
        if (id) ctx.seedPluginState(*id, std::move(f->pluginState));
        return id;
      }
    return firstDevice(ctx, doc::ops::addPluginDevice(p, ctx.store().ids(), at.track, std::move(*ref), inst, at.index), at);
  }
  if (patch.starts_with(doc::kModuleItemPrefix)) {  // GU.4: a built-in module: its group preset
    const doc::ModuleInfo* m = doc::findModule(patch.substr(doc::kModuleItemPrefix.size()));
    if (m == nullptr) return Error{ErrorCode::NotFound, "unknown module '" + std::string(patch) + "'", {}};
    if (m->instrument) {  // GU.8: an instrument module takes the notes of a MIDI track with an empty path
      // (GU.11: as an instrument did — only on a MIDI track: no notes reach an audio track's path)
      if (const doc::Track* t = doc::findTrackPtr(p, at.track); t == nullptr || t->kind != doc::TrackKind::Midi)
        return Error{ErrorCode::InvalidArgument, "instruments go on MIDI tracks", {}};
      if (!m->noteDevice.empty())  // DR.4: a preset with a note device (Drum Machine) goes on the path whole
        return firstDevice(ctx, doc::ops::addDevice(p, ctx.store().ids(), at.track, std::string(patch), doc::DeviceKind::Instrument), at);
      return firstDevice(ctx, doc::ops::pasteBlocksAtNotes(p, ctx.store().ids(), at.track, newModuleBlocks(ctx, *m)), at);
    }
    // GU.11: an effect module goes onto the path at the slot (its group: one block of the chain). AQ.7: with its default
    // preset, that one's blocks.
    if (const auto def = m->noteDevice.empty() ? ctx.library().defaultBlocks(m->name, patch) : nullptr)
      return firstDevice(ctx, doc::ops::pasteDevices(p, ctx.store().ids(), at.track, doc::ops::deviceSetOf(*def), at.index), at);
    return firstDevice(ctx, doc::ops::addDevice(p, ctx.store().ids(), at.track, std::string(patch), doc::DeviceKind::AudioEffect, at.index), at);
  }
  if (patch.starts_with(doc::kMetaDevicePrefix)) {  // TMM.10: a chain meta device, its kind from the slot
    const meta::Type* t = meta::findType(patch.substr(doc::kMetaDevicePrefix.size()));
    if (t == nullptr) return Error{ErrorCode::NotFound, "unknown module '" + std::string(patch) + "'", {}};
    auto k = doc::ops::metaDeviceKindAt(p, *t, at.track, at.index);
    if (!k) return std::move(k).error();
    if (doc::DevicePtr def = ctx.library().defaultPreset(deviceDisplayName(ctx, patch), patch); def && def->patch == patch) {
      auto d = std::make_shared<doc::Device>(*def);
      d->kind = *k;
      return firstDevice(ctx, doc::ops::pasteDevices(p, ctx.store().ids(), at.track, doc::ops::singleDevice(std::move(d)), at.index), at);
    }
    return firstDevice(ctx, doc::ops::addMetaDevice(p, ctx.store().ids(), at.track, std::string(patch.substr(doc::kMetaDevicePrefix.size())),
                                                    at.index), at);
  }
  if (doc::DevicePtr def = ctx.library().defaultPreset(deviceDisplayName(ctx, patch), patch); def && def->kind == kind)
    return firstDevice(ctx, doc::ops::pasteDevices(p, ctx.store().ids(), at.track, doc::ops::singleDevice(std::move(def)), at.index), at);
  return firstDevice(ctx, doc::ops::addDevice(p, ctx.store().ids(), at.track, std::string(patch), kind, at.index), at);
}

Result<doc::DeviceId> loadDeviceItem(ViewContext& ctx, std::string_view path, DeviceSlot at) {
  // GU.2: a group preset is pasted whole (fresh ids). AQ.7: at the slot, as the one device it was saved from (a rack's
  // chains stay parallel; an instrument takes the instrument's place), beside the path when nothing passes through it.
  if (libraryItemOf(path) == LibraryItem::Preset)
    if (auto pf = presetAt(path); pf && pf->groupPreset())
      return firstDevice(ctx, doc::ops::pasteDevices(*ctx.doc(), ctx.store().ids(), at.track,
                                                     doc::ops::deviceSetOf(std::move(pf->blocks)), at.index, at.chain), at);
  if (at.chain.valid()) return intoChain(ctx, at, [&](DeviceSlot off) { return loadDeviceItem(ctx, path, off); });
  if (const std::string_view patch = catalogPatchOf(path); !patch.empty()) {
    doc::DeviceKind kind = doc::DeviceKind::AudioEffect;
    if (patch == doc::kInstrumentRack) kind = doc::DeviceKind::Instrument;
    return addCatalogDevice(ctx, patch, kind, at);
  }
  auto pf = presetAt(path);
  if (!pf) return std::move(pf).error();
  if (doc::isPluginDevice(*pf->device))  // VP.7: its state goes to the new instance
    return pastePluginPreset(ctx, pf->device, std::move(pf->pluginState), at);
  Result<doc::DevicePtr> d = std::move(pf->device);
  if (doc::isMetaDevice(**d))  // TMM.10: a meta device's preset takes the kind its slot gives (an instrument, a voice)
    if (const meta::Type* t = meta::findType(doc::metaDeviceType(**d))) {
      auto k = doc::ops::metaDeviceKindAt(*ctx.doc(), *t, at.track, at.index);
      if (!k) return std::move(k).error();
      auto c = std::make_shared<doc::Device>(**d);
      c->kind = *k;
      *d = std::move(c);
    }
  return firstDevice(ctx, doc::ops::pasteDevices(*ctx.doc(), ctx.store().ids(), at.track, doc::ops::singleDevice(std::move(*d)),
                                                 at.index), at);
}

Status hotSwapDevice(ViewContext& ctx, doc::DeviceId target, std::string_view path, std::string* also) {
  const auto tellBeside = [&](const doc::ops::Edit& e) {  // BR25.E: it does not pass on the sound the old one did
    if (const std::string note = besideNote(ctx, e.beside); also != nullptr && !note.empty()) *also += (also->empty() ? "" : ". ") + note;
  };
  if (const doc::Device* cur = ctx.findDevice(target).device; cur != nullptr && doc::isGroupDevice(*cur)) {  // AQ.7: a module
    const std::string item = presetItemOf(ctx, target);
    if (!item.starts_with(doc::kModuleItemPrefix))
      return Error{ErrorCode::InvalidArgument, "only a module's preset can be swapped in place", {}};
    doc::BlockSet with;
    if (const std::string_view patch = catalogPatchOf(path); !patch.empty()) {
      const std::string_view key = std::string_view(item).substr(doc::kModuleItemPrefix.size());
      const doc::ModuleInfo* m = doc::findModule(key);
      if (patch == item && m != nullptr) with = newModuleBlocks(ctx, *m);
      markDefault(with);
    } else {
      auto f = presetAt(path);
      if (!f) return std::move(f).error();
      if (f->item == item) with = std::move(f->blocks);
    }
    if (with.empty()) return Error{ErrorCode::InvalidArgument, "a preset of another device cannot replace this device", {}};
    const doc::ops::EditResult e = doc::ops::swapModule(*ctx.doc(), ctx.store().ids(), target, std::move(with), also);
    Status s = dispatchEdit(ctx, e);
    if (s) tellBeside(*e);
    return s;
  }
  doc::DevicePtr with;
  std::vector<uint8_t> pluginState;
  if (const std::string_view patch = catalogPatchOf(path); !patch.empty()) {
    if (patch.starts_with(doc::kModuleItemPrefix))  // GU.4: a module is a group of blocks, not one device
      return Error{ErrorCode::InvalidArgument, "a module cannot replace a device (drop it into the track instead)", {}};
    const doc::Device* cur = ctx.findDevice(target).device;
    if (cur == nullptr) return Error{ErrorCode::NotFound, "the device is gone", {}};
    if (doc::isPluginDevicePatch(patch)) {  // VP.13a (review L9): a scanned plugin — its description, its default preset
      std::optional<doc::PluginRef> ref = catalogPlugin(ctx, patch);
      if (!ref) return Error{ErrorCode::NotFound, "the plugin '" + std::string(patch) + "' is not in the plugin scan", {}};
      if (const std::string def = ctx.library().defaultPresetPath(ref->name); !def.empty() && fs::exists(pathFromUtf8(def)))
        if (auto f = presetOfFile(def); f && f->device && f->device->patch == patch && f->blocks.devices.size() <= 1) {
          with = std::move(f->device);
          pluginState = std::move(f->pluginState);
        }
      if (!with) with = std::make_shared<const doc::Device>(doc::makePluginDevice(std::move(*ref), cur->kind == doc::DeviceKind::Instrument));
    }
    if (!with) with = ctx.library().defaultPreset(deviceDisplayName(ctx, patch), patch);
    if (!with && patch.starts_with(doc::kMetaDevicePrefix)) {  // TMM.10: a fresh meta device: the type's default state
      const meta::Type* t = meta::findType(patch.substr(doc::kMetaDevicePrefix.size()));
      if (t == nullptr) return Error{ErrorCode::NotFound, "unknown module '" + std::string(patch) + "'", {}};
      auto m = std::make_shared<doc::Device>(*doc::makeDevice(doc::DeviceId{1}, std::string(patch), cur->kind));
      m->meta = std::make_shared<const doc::MetaMap>(doc::MetaMap{doc::MetaEntry{"", doc::defaultMetaInstance(*t)}});
      with = std::move(m);
    }
    if (!with) with = doc::makeDevice(doc::DeviceId{1}, std::string(patch), cur->kind);
    doc::BlockSet one;
    one.devices.push_back(with);
    markDefault(one);
    with = one.devices.front();
  } else {
    auto f = presetAt(path);
    if (!f) return std::move(f).error();
    if (f->groupPreset()) return Error{ErrorCode::InvalidArgument, "a module cannot replace a device (drop it into the track instead)", {}};
    with = std::move(f->device);
    pluginState = std::move(f->pluginState);
  }
  const std::vector<std::string> params = deviceParamNames(ctx, *with);
  const doc::ops::EditResult e = doc::ops::replaceDevice(*ctx.doc(), ctx.store().ids(), target, *with, params);
  Status s = dispatchEdit(ctx, e);
  if (s) tellBeside(*e);
  if (s) ctx.seedPluginState(target, std::move(pluginState));  // VP.7: a plugin preset's state, to the live instance
  return s;
}

Result<doc::TuningFile> readTuningItem(std::string_view path, double referenceHz) {
  auto text = doc::readTextFile(path);
  if (!text) return std::move(text).error();
  if (endsWithFolded(path, ".scl")) {
    auto scl = tuning::parseScl(*text, path);
    if (!scl) return std::move(scl).error();
    auto def = doc::makeScaleDef(std::move(*scl), std::nullopt, referenceHz);
    if (!def) return std::move(def).error();
    return doc::TuningFile{stemOf(path), doc::Colour{}, std::move(*def)};
  }
  return doc::parseTuning(*text, path);
}

Result<std::string> loadTuningItem(ViewContext& ctx, std::string_view path, const TuningTarget* target, TuningEdit* edit) {
  const doc::Project& p = *ctx.doc();
  double ref = tuning::kDefaultReferenceHz;
  if (target != nullptr)
    if (const doc::TuningDef* cur = targetTuning(p, *target)) ref = cur->referenceHz;
  auto t = readTuningItem(path, ref);
  if (!t) return std::move(t).error();
  if (target != nullptr) {
    if (targetTuning(p, *target) == nullptr) return Error{ErrorCode::NotFound, "the tuning's owner is gone", {}};
    TuningEdit once(ctx, *target);
    if (Status s = (edit != nullptr ? *edit : once).apply(t->def, MosGesture::Commit); !s) return std::move(s).error();
    return tuningTargetLabel(*ctx.doc(), *target) + ": " + t->name;
  }
  const doc::Colour colour = t->colour;  // a .scl: the default grey (the panel's swatch recolours it)
  if (Status s = dispatchEdit(ctx, doc::ops::addMainTuning(p, ctx.store().ids(), t->name, t->def, colour)); !s)
    return std::move(s).error();
  return "Main tuning \xE2\x80\x9C" + t->name + "\xE2\x80\x9D added";
}

Result<doc::ClipRef> loadClipItem(ViewContext& ctx, std::string_view path, doc::TrackId track, Ticks start) {
  if (isMidiFilePath(path)) {  // MF.2: imported (its tracks, tempo when the project has no clips); the first clip
    const std::string paths[1] = {std::string(path)};
    auto r = importMidiFiles(ctx, paths, track, std::max<Ticks>(0, start));
    if (!r) return std::move(r).error();
    if (r->clips.empty()) return Error{ErrorCode::NotFound, "no notes", {}};
    return r->clips.front();
  }
  auto f = ctx.library().readClip(path);
  if (!f) return std::move(f).error();
  doc::IdSource& ids = ctx.store().ids();
  doc::Snapshot snap = ctx.doc();
  const doc::TrackKind want = f->clip.audio ? doc::TrackKind::Audio : doc::TrackKind::Midi;
  doc::Batch batch;
  batch.label = "Add Clip";
  const doc::Track* t = doc::findTrackPtr(*snap, track);
  if (t == nullptr || t->kind != want) {  // a new track of the clip's kind after the selected one
    const doc::TrackId after = t != nullptr && t->kind != doc::TrackKind::Return && t->kind != doc::TrackKind::Master ? track : doc::TrackId{};
    auto nt = doc::ops::createTrack(*snap, ids, want, after, {}, doc::ops::freeTrackColour(*snap, after));
    if (!nt) return std::move(nt).error();
    doc::ChangeSet cs;
    auto next = doc::apply(snap, nt->command, cs);
    if (!next) return std::move(next).error();
    snap = std::move(*next);
    batch.commands.push_back(nt->command);
    track = nt->tracks.at(0);
  }
  std::optional<doc::SampleRef> newSample;
  doc::ClipSlot clip = f->clip;
  if (f->clip.audio) {
    doc::SampleRef s = *f->sample;
    // Reuse the project's entry of the same file; else a new entry (absolute path: projects reference samples, T5.8).
    const std::string key = library::foldedPathKey(s.path);
    doc::SampleId reuse;
    for (const doc::SampleResolution& r : ctx.sampleResolutions())
      if (!r.path.empty() && library::foldedPathKey(r.path) == key) reuse = r.id;
    doc::AudioClip a = *clip.audio;
    if (reuse.valid() && doc::findSample(*snap, reuse)) {
      a.sample = reuse;
    } else {
      std::error_code ec;
      if (!fs::exists(pathFromUtf8(s.path), ec)) return Error{ErrorCode::NotFound, "the clip's sample is missing: " + s.path, {}};
      s.id = ids.sample();
      newSample = s;
    }
    clip.audio = std::make_shared<const doc::AudioClip>(std::move(a));
  }
  auto placed = doc::ops::placeClip(*snap, ids, track, clip, std::max<Ticks>(0, start), newSample);
  if (!placed) return std::move(placed).error();
  batch.commands.push_back(placed->command);
  // TU.3: the clip's tuning travels as a definition; it plays in the project's tuning with that definition, else in a
  // new named tuning (unless the track it lands on already resolves to that definition: then it simply inherits).
  if (f->tuning) {
    const std::optional<doc::TrackPath> at = doc::findTrack(*snap, track);
    const doc::TuningDef* trackDef = at ? doc::effectiveTuning(*snap, *at) : nullptr;
    if (!trackDef || !(*trackDef == *f->tuning)) {
      doc::TuningId id;
      for (const doc::TuningSlotPtr& s : *snap->tunings)
        if (s->def == *f->tuning) {
          id = s->id;
          break;
        }
      if (!id.valid()) {
        auto added = doc::ops::addMainTuning(*snap, ids, nextTuningName(*snap), *f->tuning, doc::Colour{0x808080});
        if (!added) return std::move(added).error();
        id = added->tunings.front();
        batch.commands.push_back(added->command);
      }
      batch.commands.push_back(doc::SetClipTuning{placed->clips.at(0), doc::TuningAssignment::mainTuning(id)});
    }
  }
  if (Status s = ctx.store().dispatch(doc::Command{std::move(batch)}); !s) return std::move(s).error();
  return placed->clips.at(0);
}

std::string presetDeviceName(const ViewContext& ctx, doc::DeviceId device) {
  const doc::Device* d = ctx.findDevice(device).device;
  if (d == nullptr) return {};
  if (doc::rackOf(*ctx.doc(), device)) return deviceDisplayName(ctx, presetItemOf(ctx, device));
  return doc::isGroupDevice(*d) ? std::string(moduleNameOf(d->module)) : deviceDisplayName(ctx, *d);
}

std::string presetSavePath(ViewContext& ctx, doc::DeviceId device, std::string_view name) {
  const std::string item = presetItemOf(ctx, device), of = presetDeviceName(ctx, device);
  return item.empty() || of.empty() ? std::string() : ctx.library().presetPath(item, of, name);
}

namespace {
// PS.1: the device is now the preset written to `path` (its title: the name, "modified" from the next change on). One undo step.
void nowIs(ViewContext& ctx, doc::DeviceId device, const std::string& path) {
  const doc::DeviceLoc l = ctx.findDevice(device);
  if (l.device == nullptr || l.track == nullptr || (doc::isGroupDevice(*l.device) && l.device->module.empty())) return;
  (void)ctx.store().dispatch(doc::SetDevicePreset{device, doc::presetMarkText({stemOf(path), false, doc::presetContent(l.track->devices, device)})});
}
}  // namespace

Result<std::string> saveDevicePreset(ViewContext& ctx, doc::DeviceId device, bool asDefault, std::string* also, std::string_view as) {
  const doc::Device* d = ctx.findDevice(device).device;
  if (d == nullptr) return Error{ErrorCode::NotFound, "the device is gone", {}};
  Library& lib = ctx.library();
  if (const std::optional<doc::RackInfo> rack = doc::rackOf(*ctx.doc(), device); rack || doc::isGroupDevice(*d)) {
    // AQ.7: a module, a rack or a user's group: everything in it (the device alone is an empty shell).
    const std::string item = presetItemOf(ctx, device);
    if (asDefault && !hasDefaultPreset(ctx, device)) return Error{ErrorCode::InvalidArgument, "it has no default preset", {}};
    Result<doc::ops::PresetBlocks> kept = doc::ops::presetBlocks(
        *ctx.doc(), rack ? doc::ops::rackBlocks(*rack) : std::vector<doc::DeviceId>{device});
    if (!kept) return std::move(kept).error();
    if (kept->strokes && also != nullptr) *also = doc::ops::kNoStrokesInPreset;
    doc::BlockSet& blocks = kept->blocks;
    const std::string name = rack ? deviceDisplayName(ctx, item) : std::string(moduleNameOf(d->module));
    if (asDefault) return lib.saveDefaultPreset(blocks, item, name);
    auto path = item.empty() || name.empty() ? lib.saveGroupPreset(blocks, d->name.empty() ? std::string_view("Group") : d->name)
                                             : lib.savePreset(std::move(blocks), item, name, as, !as.empty());
    if (path && as.empty()) lib.pendingRename = *path;
    if (path && !as.empty() && !rack) nowIs(ctx, device, *path);
    return path;
  }
  const std::string name = deviceDisplayName(ctx, *d);
  // VP.7: a plugin device's preset holds its instance's state (and no project state file name).
  std::vector<uint8_t> state;
  doc::Device copy = *d;
  if (doc::isPluginDevice(*d) && d->plugin) {
    state = ctx.pluginStateOf(device);
    auto ref = std::make_shared<doc::PluginRef>(*d->plugin);
    ref->state.clear();
    copy.plugin = std::move(ref);
  }
  if (asDefault) {
    return lib.saveDefaultPreset(copy, name, state);
  }
  auto path = lib.savePreset(copy, name, as, state, !as.empty());
  if (path && as.empty()) lib.pendingRename = *path;
  if (path && !as.empty()) nowIs(ctx, device, *path);
  return path;
}

bool savePresetWithStatus(ViewContext& ctx, doc::DeviceId device, bool asDefault) {
  std::string also;
  auto r = saveDevicePreset(ctx, device, asDefault, &also);
  if (!r) {
    ctx.setStatus((asDefault ? "Save as Default Preset: " : "Save Preset: ") + r.error().message);
    return false;
  }
  ctx.setStatus((asDefault ? "Default preset saved: " : "Preset saved: ") + *r + (also.empty() ? "" : ". " + also));
  return true;
}

bool canHotSwapPresets(const ViewContext& ctx, doc::DeviceId device) {
  const std::string item = presetItemOf(ctx, device);
  return !item.empty() && item != doc::kAudioEffectRack && item != doc::kInstrumentRack;
}

bool hotSwapPresets(ViewContext& ctx, doc::DeviceId device) {
  const doc::Device* d = ctx.findDevice(device).device;
  if (d == nullptr) return false;
  if (!canHotSwapPresets(ctx, device)) {
    ctx.setStatus("Hot-Swap: a group of your own and a rack have no presets to swap in place");
    return false;
  }
  HotSwapTarget t;
  t.kind = HotSwapTarget::Kind::Device;
  t.device = device;
  t.patch = presetItemOf(ctx, device);
  t.label = doc::isGroupDevice(*d) ? deviceDisplayName(ctx, t.patch) : deviceDisplayName(ctx, *d);
  if (!ctx.library().requestHotSwap(t)) {
    ctx.setStatus("Hot-Swap needs the browser");
    return false;
  }
  return true;
}

void appendPresetItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, doc::DeviceId device) {
  ViewContext* c = &ctx;
  items.push_back(ui::MenuItem::item("Save Preset", [c, device] { (void)savePresetWithStatus(*c, device, false); }));
  if (hasDefaultPreset(ctx, device))
    items.push_back(ui::MenuItem::item("Save as Default Preset", [c, device] { (void)savePresetWithStatus(*c, device, true); }));
  if (canHotSwapPresets(ctx, device))  // (AQ.7: a rack or a user's own group has none to swap in)
    items.push_back(ui::MenuItem::item("Hot-Swap Presets\xE2\x80\xA6", [c, device] { (void)hotSwapPresets(*c, device); }));
}

Result<std::string> saveTuningToLibrary(ViewContext& ctx, const TuningTarget& target) {
  const doc::Project& p = *ctx.doc();
  const doc::TuningDef* def = targetTuning(p, target);
  if (def == nullptr) return Error{ErrorCode::NotFound, "the tuning is gone", {}};
  doc::TuningFile f;
  f.def = *def;
  f.name = tuningSummary(*def);
  if (const doc::TuningSlot* s = doc::findTuning(p, targetTuningId(p, target))) {  // TU.3: always a named tuning
    f.name = s->name;
    f.colour = s->colour;
  }
  auto path = ctx.library().saveTuning(f);
  if (path) ctx.library().pendingRename = *path;
  return path;
}

}  // namespace pq::views
