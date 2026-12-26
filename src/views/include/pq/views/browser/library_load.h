#pragma once

// Bringing user-library items into the project and saving project items into the library (T5.11; docs/plans/M5.md
// T5.11), shared by the browser (Enter, double-click, hot-swap), the Device view (its menus, drops on a chain) and the
// tuning chips. Every load is one undo step.
//
// Items are named by path: a library file (.pqpreset, .pqtuning, .scl, .pqclip) or a built-in item ("pqdaw-device:<id>",
// catalogItemPath: a module "module:<key>", a native engine "meta:<type>", a rack spawn — what the browser lists under
// Instruments / Audio Effects / Meta Modules; VP.7: a scanned plugin "plugin:<format>:<uid>", from the Plugins category,
// added as the Device view's + menu adds it, ops::addPluginDevice, or from its default preset).
//
// VP.7: a plugin device's preset holds its instance's state (PresetFile::pluginState: ViewContext::pluginStateOf at the
// save); loading it pastes the device and hands the state to its instance (ViewContext::seedPluginState), hot-swap
// too.
//
// UI thread only.

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/core/result.h"
#include "pq/core/time.h"
#include "pq/document/commands.h"
#include "pq/document/library_files.h"
#include "pq/document/model.h"
#include "pq/meta/type.h"
#include "pq/views/view_context.h"

namespace pq::doc {
struct ModuleInfo;  // pq/document/modules.h
struct FactoryPreset;  // pq/document/module_presets.h
}
namespace pq::ui {
struct MenuItem;  // pq/ui/overlay.h
}

namespace pq::views {

class TuningEdit;  // pq/views/mos_wheel/mos_wheel.h

inline constexpr std::string_view kCatalogScheme = "pqdaw-device:";
std::string catalogItemPath(std::string_view patch);
// The patch of a catalog item path ("" when `path` is not one).
std::string_view catalogPatchOf(std::string_view path) noexcept;

// PS.1: a preset that ships with the program as a library path ("pqdaw-preset:compressor/Vocal Level"): every load below, a
// drag and the node menu take it as they take a preset file. It is no file: nothing writes, renames or deletes it.
inline constexpr std::string_view kFactoryPresetScheme = "pqdaw-preset:";
std::string factoryPresetPath(const doc::FactoryPreset& f);
const doc::FactoryPreset* factoryPresetOf(std::string_view path) noexcept;  // null: not one

// What a library path holds.
enum class LibraryItem : uint8_t { None, CatalogDevice, Preset, Tuning, Clip };
LibraryItem libraryItemOf(std::string_view path) noexcept;

// Where a device goes: a track's main path at `index` (doc::kAppend: the end).
struct DeviceSlot {
  doc::TrackId track;
  uint32_t index = doc::kAppend;
  // GU.9: valid: into this rack chain (a chain group) at `index` among its devices (added off the path, then moved in:
  // one undo step).
  doc::DeviceId chain;
  // BR25.E: gets the blocks that were left beside the path (doc::ops::Edit::beside); null: not asked for.
  std::vector<doc::DeviceId>* beside = nullptr;
};

// The device's display name: a module's ("Utility"), a native engine's type's ("Wavetable"), a rack's ("Audio Effect
// Rack"), else its patch.
std::string deviceDisplayName(const ViewContext& ctx, const doc::Device& d);
std::string deviceDisplayName(const ViewContext& ctx, std::string_view patch);

// TMM.10: the meta-module types offered as chain devices (those with a face that may be a chain device), in
// registration order: the "Modules" of the device menus and the browser.
// GU.7: `project` — where every module is offered (a track's circuit, the browser, the band menu): without the engines
// a module is built around (doc::moduleOfEngine). SMU: never an engine whose module is an instrument (the Sampler): the
// Device view lists that module with the instruments, so one Sampler everywhere.
std::vector<const meta::Type*> metaModuleTypes(bool project = false);

// A new built-in item with its default preset (Library::defaultPreset) when the User Library has one. Returns the new
// device's id. TMM.10: a "meta:<type>" patch is a native engine (doc::ops::addMetaDevice; its kind follows the slot,
// `kind` is ignored), its default preset applied with that kind. GU.11: a module "module:<key>" is its group preset on
// the path at the slot (doc::ops::addDevice; an instrument module takes the notes of a MIDI track with an empty path,
// else lands off it: doc::ops::pasteBlocksAtNotes); the id is its group's.
Result<doc::DeviceId> addCatalogDevice(ViewContext& ctx, std::string_view patch, doc::DeviceKind kind, DeviceSlot at);
// Loads a built-in item or a preset into a chain. Returns the new device's id.
Result<doc::DeviceId> loadDeviceItem(ViewContext& ctx, std::string_view path, DeviceSlot at);
// BR25.E (edit_devices.h "SOUND STAYS"): what the user is told about block `d`, which stands beside a signal path since the sound there
// would not come out of it again: what to do with it, when its output goes nowhere yet.
std::string besideNote(const ViewContext& ctx, doc::DeviceId d);
// The same of several (what an edit left beside the path: doc::ops::Edit::beside): the first whose output goes nowhere yet, else the
// first; "": none.
std::string besideNote(const ViewContext& ctx, std::span<const doc::DeviceId> beside);
// That as the status line, the block shown in the Device view (ViewContext::showFreeBlock). False, nothing done: there is none.
bool showBeside(ViewContext& ctx, std::span<const doc::DeviceId> beside);
// TX.node-menu: the device a preset file holds (its own ids: give it fresh ones, e.g. through
// doc::ops::pasteDevices), for callers that place it themselves.
Result<doc::DevicePtr> libraryDeviceOf(std::string_view path);
// GU.2: a group preset's block set (doc::PresetFile::groupPreset: the group, everything inside it, their wires), or an
// empty set for any other file (a one-device preset). Errors: unreadable, not a preset that parses.
Result<doc::BlockSet> libraryBlocksOf(std::string_view path);
// AQ.7: what a preset of `device` is one of, as the catalog and a preset file name it (doc::PresetFile::item): a module's
// "module:<key>", a rack's patch (any block of the rack itself), "" for a user's own group; any other block's patch.
std::string presetItemOf(const ViewContext& ctx, doc::DeviceId device);
// AQ.7: whether a default preset of it is what a new one starts from ("Save as Default Preset"): a module, a native
// engine, a plugin (not a rack, a user's own group, or a module that comes with a note device).
bool hasDefaultPreset(const ViewContext& ctx, doc::DeviceId device);
// AQ.7: the blocks of a new module `m`: its default preset's, else its definition's (doc::moduleBlocks).
doc::BlockSet newModuleBlocks(ViewContext& ctx, const doc::ModuleInfo& m);
// Hot-swap: the preset at `path` replaces `target` in place (doc::ops::replaceDevice; wires and macro
// mappings onto params the new device still has are kept; AQ.7: a module's doc::ops::swapModule). `also`: a sentence for the user about
// what the preset met there ("": nothing).
Status hotSwapDevice(ViewContext& ctx, doc::DeviceId target, std::string_view path, std::string* also = nullptr);
// The params a block has (its library description's).
std::vector<std::string> deviceParamNames(const ViewContext& ctx, const doc::Device& d);

// A tuning file (.pqtuning, or a Scala .scl at `referenceHz`) as a library tuning (name = the file's stem for .scl).
Result<doc::TuningFile> readTuningItem(std::string_view path, double referenceHz = tuning::kDefaultReferenceHz);
// Loads a tuning: into `target` (hot-swap: its tuning becomes the file's; one undo step), or (no target) as a new main
// tuning. Returns the label of what changed. TW.1: the notes go along; `edit` (of that target): the session the step belongs
// to, for one tuning after another (none: a session of its own).
Result<std::string> loadTuningItem(ViewContext& ctx, std::string_view path, const TuningTarget* target, TuningEdit* edit = nullptr);

// Loads a clip file at `start` onto `track` (a track of the clip's kind), else onto a new track of its kind after
// `track` (one undo step together). An audio clip's sample joins the project's table (or reuses the entry of the same
// resolved file). MF.2: a .mid / .midi file is imported (pq/views/midi_import.h importMidiFiles: its first track onto
// `track` when it is a MIDI track, the others on new tracks after it); returns its first clip.
Result<doc::ClipRef> loadClipItem(ViewContext& ctx, std::string_view path, doc::TrackId track, Ticks start);

// Saves (the Device view's menus): the device as a preset / as its device's default preset (AQ.7: a module, a rack or a
// group whole, but for what an EQ brush painted; a user's own group as a group preset). Returns the written path; `also`: a
// sentence for the user about what was left out ("" as it was: nothing).
// PS.1: `as`: the preset's name — the file of that name is written, also over one that is there (the caller has asked: presetSavePath);
// and the device then has that preset (Device::preset: one undo step); "": a free name after the device, renamed inline in the
// browser, no edit of the project.
Result<std::string> saveDevicePreset(ViewContext& ctx, doc::DeviceId device, bool asDefault, std::string* also = nullptr,
                                     std::string_view as = {});
// PS.1: what the device's presets are filed under ("Compressor", a plugin's name; "": a user's own group) and where one called
// `name` goes ("": nowhere, no User Library or no presets of its own).
std::string presetDeviceName(const ViewContext& ctx, doc::DeviceId device);
std::string presetSavePath(ViewContext& ctx, doc::DeviceId device, std::string_view name);
// SV.1b: what the block menus of the circuit and the Device view run, with a line in the status bar. Save Preset (the
// browser then takes its name in place) / Save as Default Preset; false: not saved.
bool savePresetWithStatus(ViewContext& ctx, doc::DeviceId device, bool asDefault);
// Hot-Swap Presets: the browser offers the presets of `device` and swaps the picked one in (hotSwapDevice). Not for a rack
// or a user's own group (canHotSwapPresets).
bool canHotSwapPresets(const ViewContext& ctx, doc::DeviceId device);
bool hotSwapPresets(ViewContext& ctx, doc::DeviceId device);
// The three as menu items, as far as each applies to `device`. (The circuit: only for what has no preset list, views::hasPresets.)
void appendPresetItems(std::vector<ui::MenuItem>& items, ViewContext& ctx, doc::DeviceId device);
// A tuning ("Save to Library": the tunings panel, a tuning chip).
Result<std::string> saveTuningToLibrary(ViewContext& ctx, const TuningTarget& target);

// T5.12: an arrangement clip in a Clips drag payload (pq/ui/drag.h: ids = packed clip references).
inline uint64_t packClipRef(const doc::ClipRef& r) noexcept {
  return (static_cast<uint64_t>(r.track.value) << 32) | r.clip.value;
}
inline doc::ClipRef unpackClipRef(uint64_t v) noexcept {
  return doc::ClipRef{doc::TrackId{static_cast<uint32_t>(v >> 32)}, doc::ClipId{static_cast<uint32_t>(v)}};
}

}  // namespace pq::views
