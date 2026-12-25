#pragma once

// The browser's data (T5.10; SPEC §9.1): places, the index, tags and the preview, as the views see them. The ViewContext
// owns one (ctx.library()).
//
//   places   the User Library, the current project's folder and the folders the user added (a drop of a folder on the
//            arrangement or the browser, the sidebar's "Add Folder…"). The added folders are the app's to persist
//            (setFoldersListener); the project place follows the context's project directory.
//   index    the app gives a library::Indexer (setIndexer: the live index, places pushed to it whenever they change;
//            the indexer's onChange is posted to the UI thread as indexChanged()); tests and scenes give a fixed
//            library::Index (setIndex). Either way index() is an immutable snapshot.
//   tags     a library::TagStore (in memory unless setTagFile names its tags.json: tests never touch the user's
//            %LOCALAPPDATA%); entryTags() is the search's view of it, rebuilt when the index or the tags change.
//   preview  the app's PreviewPort (the cue-bus player, pq/views/browser/preview_port.h); null in tests without one.
//            SP.1: its settings (on / off, Raw / Sync, volume) are here, so the browser's strip and the sample picker
//            audition alike (playPreview).
//   usage    SP.1: a library::UsageStore — how often each sample was placed (noteSampleUse: the lane drop, the browser's
//            Enter, the sample picker, a Sampler's sample). In memory unless setUsageFile names its usage.json (tests
//            never touch the user's %LOCALAPPDATA%); with a file, every change is written by a library::UsageSaver on
//            its own thread, debounced. usedSamples() is the most-used list of an index snapshot (the picker's empty
//            query).
// Changes notify view_change::kLibrary.
//
// UI thread only.

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "pq/document/library_files.h"
#include "pq/document/module_presets.h"
#include "pq/library/index.h"
#include "pq/library/search.h"
#include "pq/library/tags.h"
#include "pq/library/usage.h"
#include "pq/views/view_context.h"

namespace pq::library {
class Indexer;
}

namespace pq::views {

class ViewContext;
class PreviewPort;

// T5.11: what the browser hot-swaps (the device title bar's preset slot, a tuning chip): while set, the list shows only
// what fits (the device's presets, or the tunings) and selecting an item loads it in place (one undo step each).
struct HotSwapTarget {
  enum class Kind : uint8_t { None, Device, Tuning };
  Kind kind = Kind::None;
  doc::DeviceId device;     // Device
  std::string patch;        // Device: whose presets are listed
  TuningTarget tuning;      // Tuning
  std::string label;        // shown in the hot-swap bar ("Saturator", "Track “Bass”")
};


class Library {
public:
  explicit Library(ViewContext& ctx);
  ~Library();
  Library(const Library&) = delete;
  Library& operator=(const Library&) = delete;

  // --- places ---
  // In sidebar order: the User Library (if set), the Samples folder (if a place of its own), the project (if titled),
  // then the added folders.
  const std::vector<library::PlaceSpec>& places() const noexcept { return places_; }
  void setUserLibrary(std::string rootUtf8);  // the app: Documents\pqdaw\User Library ("" = none)
  // Preferences → Library: moves the User Library place to another folder (the indexer re-indexes it; later saves go
  // there) and calls the user library listener (the app saves the choice). False when it is already there.
  bool changeUserLibrary(std::string_view rootUtf8);
  void setUserLibraryListener(std::function<void(const std::string&)> fn) { userLibraryListener_ = std::move(fn); }
  // T5.x-samples-folder: where new sample files go (Alt-dropped clips rendered to WAV, the samples of clips saved to the
  // User Library's Clips/). The folder set (setSamplesFolder / changeSamplesFolder), else <User Library>\Samples; ""
  // with neither. Outside the User Library and every other place it is a place of its own ("Samples", second).
  std::string samplesFolder() const;
  const std::string& samplesFolderSetting() const noexcept { return samplesFolder_; }  // "" = the default
  void setSamplesFolder(std::string rootUtf8);  // the app's choice at start ("" = the default; no listener call)
  // Preferences → Library: another Samples folder (re-indexed when it is a place) and the samples folder listener (the
  // app saves the choice). False when it is already the folder.
  bool changeSamplesFolder(std::string_view rootUtf8);
  void setSamplesFolderListener(std::function<void(const std::string&)> fn) { samplesFolderListener_ = std::move(fn); }
  // The added folders, as the app loaded them (no listener call).
  void setFolders(std::vector<std::string> rootsUtf8);
  const std::vector<std::string>& folders() const noexcept { return folders_; }
  // Adds a folder place (false when it is already a place: case-insensitive, separators normalised). Calls the folders
  // listener (the app saves).
  bool addPlace(std::string_view folderUtf8);
  bool removePlace(std::string_view folderUtf8);
  void setFoldersListener(std::function<void(const std::vector<std::string>&)> fn) { foldersListener_ = std::move(fn); }
  // TB.5: several projects are open: `dirsUtf8` are their folders (the titled ones, this context's among them, in one
  // order for all of them), each a place in every tab. One list for the whole window: the index is one, and re-lists every
  // place when its places change, which a tab switch must not do.
  void setOpenProjects(std::vector<std::string> dirsUtf8);
  // TB.5: what belongs to the user, not to a project, as `other` has it: the tags and use counts (from now on the same
  // stores: two on one file would lose each other's changes), the folders, the preview's settings. No listener is called.
  void follow(const Library& other);

  // --- index ---
  void setIndexer(library::Indexer* indexer);  // null: none (index() then returns the fixed one)
  library::Indexer* indexer() const noexcept { return indexer_; }
  void setIndex(std::shared_ptr<const library::Index> index);
  std::shared_ptr<const library::Index> index() const;
  // The indexer published (the app posts its onChange here). Notifies kLibrary.
  void indexChanged();
  // How many index publishes the views have seen (tests).
  uint64_t indexGeneration() const noexcept { return generation_; }

  // --- tags ---
  library::TagStore& tags() noexcept { return *tags_; }
  // Loads tags.json from `file` (missing = empty). Errors: Parse / Io (the store stays empty).
  Status setTagFile(const std::filesystem::path& file);
  // After an edit of tags(): saves (when a file is set), rebuilds the search's view, notifies kLibrary.
  void tagsChanged();
  std::shared_ptr<const library::EntryTags> entryTags();
  // The same for a given index snapshot (M5 review M15: index() may publish a newer one between two calls; a search
  // must pair the tags with the index it searches).
  std::shared_ptr<const library::EntryTags> entryTags(const std::shared_ptr<const library::Index>& idx);

  // --- preview ---
  void setPreview(PreviewPort* p) noexcept { preview_ = p; }
  PreviewPort* preview() const noexcept { return preview_; }
  // SP.1: the audition settings the browser's preview strip shows (session state, as before): auto-preview on selection,
  // Raw / Sync (re-pitched to the project tempo), the cue level.
  struct PreviewSettings {
    bool on = true;
    bool sync = false;
    float volumeDb = -6.0f;
  };
  const PreviewSettings& previewSettings() const noexcept { return previewSettings_; }
  void setPreviewOn(bool on) noexcept { previewSettings_.on = on; }
  void setPreviewSync(bool on) noexcept { previewSettings_.sync = on; }
  void setPreviewVolumeDb(float db);  // also sent to the port
  // Plays the sample `entry` of `idx` from `fromSeconds` with those settings (Sync: at the tempo under the insert
  // marker). False without a port or when the entry is not a sample.
  bool playPreview(const library::Index& idx, uint32_t entry, double fromSeconds = 0.0);

  // --- SP.1: use counts ---
  library::UsageStore& usage() noexcept { return *usage_; }
  // Loads usage.json from `file` (missing = empty) and saves later changes there, off this thread. Errors: Parse / Io.
  Status setUsageFile(const std::filesystem::path& file);
  // One more use of the sample file at `absPath` (`size` bytes): keyed by the index entry at that path (its file ID)
  // when the index lists it, else by path + size. Called where a placement is made (dropSamples, the Sampler drop).
  void noteSampleUse(std::string_view absPath, uint64_t size);
  // The used samples `idx` lists, most used first (library::UsageStore::resolve), cached per index snapshot and
  // usage version: free when neither changed.
  const std::vector<library::UsageStore::Used>& usedSamples(const std::shared_ptr<const library::Index>& idx);
  // Blocks until the use counts posted so far are on disk (tests; nothing without a file).
  void flushUsage();

  // --- T5.11: the User Library's files (pq/document/library_files.h; layout in docs/plans/M5.md T5.11) ---
  //   Presets/<Device>/*.pqpreset   block presets           Defaults/<Device>.pqpreset   default presets
  //   Racks/*.pqpreset              rack presets            Groups/*.pqpreset            group presets
  //   Tunings/*.pqtuning            tunings                 Clips/*.pqclip (+ Clips/Samples/)   clips
  //   Wavetables/*.pqwavetable      WT.7: Wavetable tables
  // <Device> is the device's display name ("EQ Eight"). Every save goes through doc::writeTextFileAtomic; the
  // indexer's watcher puts the file in the browser (≤ 500 ms). Errors: no User Library (tests set one in %TEMP%), I/O.
  const std::string& userLibrary() const noexcept { return userLibrary_; }
  // `sub` below the User Library (UTF-8, '\' separators); "" without one.
  std::string userPath(std::string_view sub) const;
  // A free file "<stem><ext>" in `dir` ("<stem> 2<ext>", … when taken; characters Windows refuses in names become '_').
  static std::string uniqueFile(std::string_view dir, std::string_view stem, std::string_view ext);
  // Device presets ("Save Preset": Presets/<deviceName>/<name or deviceName>.pqpreset).
  // VP.7: `pluginState` — a plugin device's state blob (PresetFile::pluginState).
  Result<std::string> savePreset(const doc::Device& d, std::string_view deviceName, std::string_view name = {},
                                 std::span<const uint8_t> pluginState = {}, bool replace = false);
  // AQ.7: a module's or a rack's: all its blocks, for the catalog item `item` (doc::PresetFile::item):
  // Presets/<deviceName>/<name or deviceName>.pqpreset, a rack Racks/<…>.pqpreset.
  // PS.1: `replace` (both): writes presetPath(name) itself, over a file that is there (the caller has asked), not a free
  // name beside it. No file says which preset its device had (doc::Device::preset).
  Result<std::string> savePreset(doc::BlockSet blocks, std::string_view item, std::string_view deviceName, std::string_view name = {},
                                 bool replace = false);
  std::string presetPath(std::string_view item, std::string_view deviceName, std::string_view name) const;  // "" without a User Library
  // PS.1: the user's presets of a device — Presets/<deviceName>/ and the folders in it, the files for `item` — by name, from
  // the index (no folder is listed; each file's head is read once, presetPatch).
  struct UserPreset {
    std::string name, path;
  };
  std::vector<UserPreset> userPresets(std::string_view item, std::string_view deviceName);
  // GU.2: "Save as Group Preset": Groups/<name>.pqpreset (a group preset: doc::serializeGroupPreset of the group's block
  // set; the node menu spawns it).
  Result<std::string> saveGroupPreset(const doc::BlockSet& blocks, std::string_view name);
  // "Save as Default Preset": Defaults/<deviceName>.pqpreset (replaced).
  Result<std::string> saveDefaultPreset(const doc::Device& d, std::string_view deviceName,
                                        std::span<const uint8_t> pluginState = {});
  Result<std::string> saveDefaultPreset(const doc::BlockSet& blocks, std::string_view item, std::string_view deviceName);  // AQ.7
  // VP.7: where that default preset is ("" without a User Library).
  std::string defaultPresetPath(std::string_view deviceName) const;
  // The default preset of a device (by display name) when it exists and is for `patch`; null otherwise. Cached by the
  // file's write time, so a new device costs one stat when nothing changed.
  doc::DevicePtr defaultPreset(std::string_view deviceName, std::string_view patch);
  // AQ.7: the blocks of a module's (`item` "module:<key>"), or null. Cached likewise.
  std::shared_ptr<const doc::BlockSet> defaultBlocks(std::string_view deviceName, std::string_view item);
  // "Save to Library" (a tuning): Tunings/<name>.pqtuning.
  Result<std::string> saveTuning(const doc::TuningFile& f);
  // A clip as `dir`/<name>.pqclip; an audio clip's sample is copied into `dir`/Samples/ (unless it already lies below
  // `dir`) and stored relative to `dir`. `sampleFile`: where the audio clip's sample is on this machine
  // (ViewContext::samplePath). `dir` "" = Clips/ of the User Library; there, with a Samples folder set
  // (samplesFolderSetting), the sample is copied into that folder instead (unless it already lies below it).
  Result<std::string> saveClip(const doc::Project& p, const doc::ClipSlot& c, std::string_view sampleFile = {},
                               std::string_view dir = {});
  // WT.7: user wavetables, Wavetables/<name>.pqwavetable (doc::WavetableFile): what the Wavetable face's selector lists
  // under User. userWavetables: the folder's files by name (the file stem; case-insensitive order; none without a User
  // Library or folder) — a directory listing, no file read. wavetablePath: where `name` saves ("" without a User
  // Library). saveWavetable writes that file, replacing one of the same name (the face asks first); readWavetable reads
  // and checks one; deleteWavetable removes it (NotFound when it is gone).
  struct UserWavetable {
    std::string name, path;
  };
  std::vector<UserWavetable> userWavetables() const;
  std::string wavetablePath(std::string_view name) const;
  Result<std::string> saveWavetable(std::string_view name, const meta::DataPtr& table);
  Result<doc::WavetableFile> readWavetable(std::string_view pathUtf8) const;
  Status deleteWavetable(std::string_view pathUtf8);
  // A library clip file read back: its clip, with the sample path resolved against the file's folder.
  Result<doc::ClipFile> readClip(std::string_view pathUtf8) const;
  // What a preset file is for: its "item" (AQ.7: a module's, a rack's), else its device's "patch", in the first 4 KiB ("":
  // unreadable). Cached by path + write time.
  std::string presetPatch(std::string_view pathUtf8);
  // The browser renames this file inline as soon as the index shows it (a preset just saved; the panel clears it).
  std::string pendingRename;
  // T5.12: renders an audio clip as it plays (gain, fades, transpose, reverse; no track devices) to a WAV file in
  // `folder` and returns its path: the app's offline clip render (null in tests and scenes without one).
  using ClipRenderer = std::function<Result<std::string>(const doc::ClipRef& clip, std::string_view folder)>;
  void setClipRenderer(ClipRenderer r) { clipRenderer_ = std::move(r); }
  const ClipRenderer& clipRenderer() const noexcept { return clipRenderer_; }
  // T5.11: hot-swap requests (the Device view, tuning chips) go to the browser panel (installBrowser sets the handler).
  // False when there is no browser.
  void setHotSwapHandler(std::function<void(const HotSwapTarget&)> fn) { hotSwapHandler_ = std::move(fn); }
  bool requestHotSwap(const HotSwapTarget& t) {
    if (!hotSwapHandler_) return false;
    hotSwapHandler_(t);
    return true;
  }
  // PS.1: the preset a device was loaded from or saved as (doc::Device::preset) and whether it was changed since; null:
  // none. Worked out once per change of the device's track, and only when a device in it has a preset.
  const doc::PresetState* preset(doc::DeviceId d) const;
  const std::string& presetName(doc::DeviceId d) const;  // its name ("" none)

private:
  void rebuildPlaces();
  struct CachedPreset {
    int64_t mtime = 0;
    std::optional<std::string> patch;  // presetPatch (its head read)
    bool read = false;                 // the whole file read (a default preset): the rest, null when it does not parse
    doc::DevicePtr device;
    std::shared_ptr<const doc::BlockSet> blocks;  // AQ.7: a preset of several blocks
    std::string item;
  };
  std::map<std::string, CachedPreset, std::less<>> presetCache_;  // by folded path
  CachedPreset* cachedPreset(const std::string& path);            // as the file is now (null: no file)
  const CachedPreset* defaultPresetFile(std::string_view deviceName);
  ClipRenderer clipRenderer_;
  std::function<void(const HotSwapTarget&)> hotSwapHandler_;
  struct TrackPresets {
    doc::TrackPtr track;  // (held: a freed track's address is never taken for a new one's)
    std::unordered_map<uint32_t, doc::PresetState> states;
  };
  mutable std::unordered_map<uint32_t, TrackPresets> presets_;  // by raw track id

  ViewContext& ctx_;
  std::string userLibrary_;
  std::string project_;
  std::vector<std::string> openProjects_;  // TB.5 (empty: only this one)
  std::vector<std::string> folders_;
  std::vector<library::PlaceSpec> places_;
  std::function<void(const std::vector<std::string>&)> foldersListener_;
  std::function<void(const std::string&)> userLibraryListener_;
  std::string samplesFolder_;
  std::function<void(const std::string&)> samplesFolderListener_;
  library::Indexer* indexer_ = nullptr;
  std::shared_ptr<const library::Index> fixed_;
  uint64_t generation_ = 0;
  std::shared_ptr<library::TagStore> tags_;  // TB.5: one for every open project (follow)
  std::shared_ptr<const library::EntryTags> entryTags_;
  std::shared_ptr<const library::Index> tagsFor_;  // the index entryTags_ was built for
  uint64_t tagsVersion_ = ~0ull;
  PreviewPort* preview_ = nullptr;
  PreviewSettings previewSettings_;
  std::shared_ptr<library::UsageStore> usage_;
  std::shared_ptr<library::UsageSaver> usageSaver_;  // with a usage file only
  std::vector<library::UsageStore::Used> used_;
  std::shared_ptr<const library::Index> usedFor_;  // the index used_ was resolved for
  uint64_t usedVersion_ = ~0ull;
  ViewContext::Subscription projectSub_;
};

// Folded comparison key of a place root ('/' → '\\', lower case, no trailing separator).
std::string placeKey(std::string_view root);

// A file-name stem Windows accepts: reserved characters → '_', no trailing dots or spaces, capped at 120 bytes, never a
// reserved device name (CON, NUL, COM1 …), "Untitled" when empty. SW.6: a name typed for a rename is valid when this
// leaves it unchanged.
std::string safeStem(std::string_view name);

}  // namespace pq::views
