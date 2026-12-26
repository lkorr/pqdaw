#pragma once

// User settings (T3.18): what pqdaw remembers between runs that is not part of a project. One JSON file,
// %APPDATA%\pqdaw\settings.json ($PQ_SETTINGS_DIR replaces the directory: tests, portable setups):
//
//   {
//     "schemaVersion": 1,
//     "audio": {
//       "driver": "asio" | "wasapi-shared" | "wasapi-exclusive",
//       "outputDevice": "Focusrite USB ASIO",  "outputName": "Focusrite USB ASIO",
//       "inputDevice": "",                      "inputName": "",
//       "sampleRate": 48000, "bufferFrames": 64, "outputChannels": 2   (inputs: what the tracks use, T6.7b)
//     },
//     "views": { "circuitShowInactive": false,           (T4.15: views::ViewPrefs)
//                "readoutHz": 30 | 60,                   (OP.2: meters and visualisers, Preferences → Display)
//                "export": { "tracks": "master" | "allTracks" | "selected", "range": "song" | "loop" | "timeSelection",
//                            "includeReturnsMaster": false, "renderAsLoop": false, "format": "wav",
//                            "sampleRate": 0 (the engine's), "bits": "pcm16" | "pcm24" | "float32",
//                            "dither": "none" | "tpdf" | "shaped", "normalize": false, "folder": "D:\Exports" } },  (EX.2)
//     "library": { "folders": ["C:\\Samples"], "userLibrary": "D:\\pqdaw User Library",   (T5.10, T5.x-library-prefs)
//                  "samplesFolder": "E:\\Samples" }                                         (T5.x-samples-folder)
//     "plugins": { "folders": ["D:\\VST3"] } (VP.3: scanned besides the default VST3 / CLAP folders)
//     "midi": { "inputs": [ { "name": "Arturia KeyStep 37", "track": true, "remote": false, "bend": 12, "mpe": "auto" } ] }
//               (T6.4; AQ.15: only the ports whose settings the user changed; a key left out: the port's default,
//                midi_input.h defaultMidiPort)
//     "flatten": { "on": false, "fromPercent": 0.3, "projectPercent": 40, "diskGb": 2 }   (AF.3, CP.11: Preferences → Audio → CPU)
//     "mtsEsp": { "master": true }   (VP.11: Preferences → MIDI → MTS-ESP Master; registered at startup when on)
//   }
//
// Saving keeps every other top-level key (later settings sections), writes a temporary file, flushes it and
// replaces the old one atomically (MoveFileExW), so a crash never leaves half a file. Reading is lenient per field:
// a missing or invalid field keeps its default (a settings file must never stop the DAW from starting), and the
// warnings say which fields were ignored.
//
// Not RT-safe (file I/O). Any thread, but the app calls it on the UI thread only.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "pq/app/midi_input.h"
#include "pq/core/result.h"
#include "pq/meta/data.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/view_context.h"

namespace pq::app {

// The settings directory ($PQ_SETTINGS_DIR, else %APPDATA%\pqdaw) and file (UTF-8 paths).
std::string userSettingsDir();
std::string userSettingsPath();

struct LoadedAudioSettings {
  views::AudioSettings settings;
  std::vector<std::string> warnings;  // fields that were present but invalid (their defaults were used)
};
// Errors: ErrorCode::NotFound when there is no file (or no "audio" section), ErrorCode::Parse when it is not JSON.
Result<LoadedAudioSettings> loadAudioSettings(const std::string& path);
Status saveAudioSettings(const std::string& path, const views::AudioSettings& s);

// The JSON text of one settings object (tests).
std::string audioSettingsJson(const views::AudioSettings& s);

// T4.15: the "views" section (views::ViewPrefs). Loading is lenient like the audio section (a missing file or section
// gives the defaults, a field of the wrong type keeps its default); saving keeps every other section.
// What is shelved cannot be asked for: a file that says Classic (ViewPrefs::circuitLayout) gives Islands.
views::ViewPrefs loadViewPrefs(const std::string& path, const views::ShelvedViews& shelved = {});
Status saveViewPrefs(const std::string& path, const views::ViewPrefs& prefs);
// VS.0: saveViewPrefs off the UI thread. A save reads, parses, rewrites and FLUSHES the file; the browser's width handle
// and the detail splitter change a preference on every pointer move, and the UI thread waited for the disk each time. The
// newest post is written once it has rested for `rest`, on the saver's own thread (made by the first post); the destructor
// writes what is pending. One owner thread.
class ViewPrefsSaver {
public:
  explicit ViewPrefsSaver(std::string path, std::chrono::milliseconds rest = std::chrono::milliseconds(300));
  ~ViewPrefsSaver();
  ViewPrefsSaver(const ViewPrefsSaver&) = delete;
  ViewPrefsSaver& operator=(const ViewPrefsSaver&) = delete;
  void post(const views::ViewPrefs& prefs);
  uint64_t writes() const;  // so far (tests)

private:
  void run();
  const std::string path_;
  const std::chrono::milliseconds rest_;
  mutable std::mutex mutex_;
  std::condition_variable wake_;
  std::optional<views::ViewPrefs> pending_;
  std::chrono::steady_clock::time_point due_{};
  uint64_t writes_ = 0;
  bool stop_ = false;
  std::thread thread_;
};

// T5.10: the "library" section: the folders the user added to the browser's Places ({"folders": ["C:\\…", …]}).
// Lenient like the others (a missing file or section: none). Each save keeps the section's other fields.
std::vector<std::string> loadLibraryFolders(const std::string& path);
Status saveLibraryFolders(const std::string& path, const std::vector<std::string>& folders);
// T5.x-library-prefs: the User Library location chosen in Preferences → Library ({"userLibrary": "D:\\…"} in the same
// section); "" = none chosen.
std::string loadUserLibrarySetting(const std::string& path);
Status saveUserLibrarySetting(const std::string& path, const std::string& rootUtf8);
// VP.3: the plugin folders the user added ({"plugins": {"folders": [...]}}), scanned besides
// pq::plugins::defaultScanFolders().
std::vector<std::string> loadPluginFolders(const std::string& path);
Status savePluginFolders(const std::string& path, const std::vector<std::string>& folders);
// VP.11: the "mtsEsp" section's "master" switch (false when absent or invalid).
bool loadMtsEspMaster(const std::string& path);
Status saveMtsEspMaster(const std::string& path, bool on);
// AF.3: the "flatten" section (lenient; a number out of its range is brought into it).
views::FlattenPrefs loadFlattenPrefs(const std::string& path);
Status saveFlattenPrefs(const std::string& path, const views::FlattenPrefs& p);
// AF.3: the folder of the sleeping tracks' renders, one for all projects: <settings dir>/flattened when $PQ_SETTINGS_DIR is
// set (test runs), else %LOCALAPPDATA%\pqdaw\flattened. Empty: none (each project's cache folder then). Not created here.
std::string flattenedDir();
// T5.x-samples-folder: the Samples folder chosen in Preferences → Library ({"samplesFolder": "E:\\…"}); "" = none.
std::string loadSamplesFolderSetting(const std::string& path);
Status saveSamplesFolderSetting(const std::string& path, const std::string& rootUtf8);
// SS.1: the songs folder, whose songs lie around the open one in the circuit ({"songsFolder": "D:\\…"}); "" = none chosen.
std::string loadSongsFolderSetting(const std::string& path);
Status saveSongsFolderSetting(const std::string& path, const std::string& rootUtf8);

// T6.4: the "midi" section: the MIDI input ports the user has seen, each with its Track switch and bend range (Preferences
// → MIDI). Lenient (a missing file or section: none; an entry without a name is skipped).
std::vector<MidiPortSetting> loadMidiSettings(const std::string& path);
Status saveMidiSettings(const std::string& path, const std::vector<MidiPortSetting>& ports);

// T5.10: where the browser keeps its index and tags.json: $PQ_LIBRARY_DIR, else <settings dir>/library when
// $PQ_SETTINGS_DIR is set (test runs of the exe never touch the user's %LOCALAPPDATA%), else
// %LOCALAPPDATA%\pqdaw\library. Empty when none can be made.
std::string libraryDataDir();
// SS.2: where the pictures of the songs in the songs folder are kept (song_picture.h); made with the first one.
std::filesystem::path songPicturesDir();
std::filesystem::path editorSizesFile();  // editor_sizes.h
// The User Library (created when missing): $PQ_USER_LIBRARY, else the location saved in the settings file
// (loadUserLibrarySetting; skipped when it cannot be created), else Documents\pqdaw\User Library (QUESTIONS Q4 / plan
// answer 4). Under $PQ_SETTINGS_DIR (test runs) there is no default: empty unless one of the first two names one.
std::string userLibraryDir();
// The Samples folder the app starts with: $PQ_SAMPLES_DIR, else loadSamplesFolderSetting (created when missing; skipped
// when it cannot be). "" = the default, <User Library>\Samples (views::Library::samplesFolder resolves it, so it follows
// a moved User Library).
std::string samplesFolderDir();
// SS.1: the songs folder the app starts with: $PQ_SONGS_DIR, else loadSongsFolderSetting. As it is set: it may be on a drive that is not
// connected, and is never made. songPlacesFile: songs.json in libraryDataDir() (empty: nothing is kept).
std::string songsFolderDir();
std::filesystem::path songPlacesFile();

// VZ.1: the "metaDefaults" section: the meta module types' saved defaults (a display module's SAVE DEFAULT,
// pq/meta/user_defaults.h), one record of numbers per type id: {"spectrogram": {"map": 2, "gamma": 1.2}, …}.
// loadMetaDefaults puts them in the store (meta::setUserDefaultData); lenient: an unknown type, a field that is not a
// number, or data its type refuses is skipped. saveMetaDefault writes one type's record (keeping every other).
void loadMetaDefaults(const std::string& path);
Status saveMetaDefault(const std::string& path, std::string_view type, const meta::DataValue& data);

}  // namespace pq::app
