#pragma once

// Audio preferences (T3.18, QUESTIONS Q12: "it must work like every DAW, with the ability to choose audio drivers").
//
// AudioPrefsPort is the plain-data interface between the preferences window (views) and the app's audio device
// manager (app: pq/app/audio_manager.h), like TransportPort for the transport: views never include engine. The app
// implements it over the engine's devices (our ASIO host, our WASAPI backend); tests and the view scenes use
// FakeAudioPrefsPort (below), which has a scripted device list.
//
// PreferencesWindow is the window itself, laid out like Live 12's Preferences → Audio tab:
//
//   ┌ Preferences ─────────────────────────────────────────────────────────── × ┐
//   │ Audio  │ Audio Device                                                     │
//   │        │   Driver Type               [ASIO                          ▾]     │
//   │        │   Audio Device              [Focusrite USB ASIO            ▾]     │  (ASIO: one driver, duplex)
//   │        │   Hardware Setup            [Hardware Setup]                     │  (ASIO: the driver's panel)
//   │        │   Audio Input Device        [Microphone (USB)              ▾]     │  (WASAPI: separate devices)
//   │        │   Audio Output Device       [Speakers (Focusrite USB)      ▾]     │
//   │        │   Output Channels           [2 ▾]                                │  (inputs: what the tracks use)
//   │        │ Sample Rate                                                      │
//   │        │   In/Out Sample Rate        [48000 ▾]                            │
//   │        │ Latency                                                          │
//   │        │   Buffer Size               [64 Samples ▾]                       │
//   │        │   Input Latency  1.33 ms · Output Latency  3.94 ms · Overall 5.27 ms │
//   │        │ Test                                                             │
//   │        │   Test Tone  [Off]   Tone Volume [-36 dB]   Tone Frequency [440 Hz] │
//   │        │   CPU Usage   2.1 %                                              │
//   │        │ status: Running · Focusrite USB ASIO · 48000 Hz · 64 samples      │
//   └────────┴──────────────────────────────────────────────────────────────────┘
//
// T5.x-library-prefs: with a ViewContext (the app, the scenes) a second tab, Library (Live's Library tab):
//
//   │ Audio   │ User Library                                                     │
//   │ Library │   Location        D:\Music\pqdaw User Library        [Browse…]   │
//   │         │ Samples Folder                                                   │
//   │         │   Location        E:\Samples                         [Browse…]   │
//   │         │ Places                                                         │
//   │         │   ┌ C:\Samples\Drums ───────────────────────────────┐            │
//   │         │   │ D:\Splice                                       │            │
//   │         │   └─────────────────────────────────────────────────┘            │
//   │         │   [Add Folder…] [Remove]                                         │
//
// T6.4: a MIDI tab (Live's Link, Tempo & MIDI → MIDI Ports): every input port the system shows or the settings remember,
// with its "Track" switch (its notes reach the tracks that listen), its "Remote" switch (AQ.15: its controllers move what
// they are mapped to) and its pitch-bend range. A device's second port starts with Track off (pq/app/midi_input.h):
//
//   │ MIDI    │ MIDI Input Ports                   Track  Remote  Bend           │
//   │         │   Launchkey MK2 49                  [On]   [On]   [±2 st ▾]      │
//   │         │   MIDIIN2 (Launchkey MK2 49)        [Off]  [On]   [±2 st ▾]      │
//   │         │   Arturia KeyStep 37 (not connected) [On]  [Off]  [±12 st ▾]     │
//   │         │ Computer MIDI Keyboard: the control bar's button (A W S E D … play degrees; Z / X equave; C / V velocity)
//
// VP.11: below it, MTS-ESP (pq/app/mts_esp.h): the master switch (greyed with the reason while LibMTS is not installed;
// a refusal — another master is active — on the status line, with Reinitialise when LibMTS can be reset), and with a
// context the project's Source (doc::SetMtsEspSource: the default tuning or one MIDI track):
//
//   │         │ MTS-ESP                                                          │
//   │         │   Master                    [On]  [Reinitialise]                 │
//   │         │   Registered as master · 2 clients                               │
//   │         │   Source (this project)     [Default tuning (Tuning A)  ▾]       │
//
// T6.8: a Warp tab (with a ViewContext; Live's Record, Warp & Launch → Warp): ViewPrefs::autoWarpLongSamples and
// ::defaultWarpMode, applied at once, kept by the app in its settings file:
//
//   │ Warp    │ Warping                                                          │
//   │         │   Auto-Warp Long Samples    [Off]                                │
//   │         │   Default Warp Mode         [Beats          ▾]                   │
//
// T6.7b: a Record tab (with a ViewContext; Live's Record, Warp & Launch → Record): ViewPrefs::recordOffsetMs, the manual
// record offset added to the measured record latency (the playback link hands it to engine::Recorder::setManualOffset):
//
//   │ Record  │ Recording                                                        │
//   │         │   Record Latency Offset     [0.00 ms]                            │
//   │         │ Saving                                                           │
//   │         │   Autosave                  [On]                                 │
//
// AS.1: Saving → Autosave is ViewPrefs::autosave (pq/app/autosave.h).
//
// OP.2: a Display tab (with a ViewContext): ViewPrefs::readoutHz, how often meters and visualisers are redrawn (two
// cells, one lit; applied at once: the Shell sets its tree's readout rate):
//
//   │ Display │ Look                                                             │
//   │         │   Theme                     [Slate ▾]                            │
//   │         │   Palette                   [Slate ▾]                            │
//   │         │   Knobs / Cables / Group Frames / Background   [Arc ▾] …         │
//   │         │   Extras                    [Chips][LED Digits][Medallions][Hazard] │
//   │         │ Animation                                                        │
//   │         │   Meter & Visualiser Rate   [30 Hz][60 Hz]                       │
//   │         │ Windows                                                          │
//   │         │   Clip Editor               [Docked][Floating]                   │
//   │         │   Circuit                   [In place][Floating]                 │
//
// PR.1: Windows → Clip Editor is ViewPrefs::floatingClipEditor (pq/views/piano_roll/clip_window.h); CW.1: Circuit is
// ViewPrefs::circuitMode (pq/views/project_patch/circuit_window.h).
// TH.1: Look → Theme is ViewPrefs::theme (a pq/ui/theme.h preset id); the host applies it (ViewContext::setThemeApplier).
// BR20.E: the rows under it choose the theme's parts on their own (ViewPrefs::themeParts, pq/ui/theme_parts.h): Palette
// (the colours of a preset), Knobs, Cables, Group Frames, Background (TH.2 style flags) and Extras (TH.3: chip plates,
// LED digits, medallions, hazard stripes, each on or off). Each shows what is drawn now (the preset's value unless
// chosen). Picking a preset in Theme sets every part; a part changed afterwards keeps the others and Theme reads
// "<preset> (modified)" (an extra last item). A part set back to the preset's value is no longer a change.
//
// VP.7: a Plugins tab (with a ViewContext holding a PluginScanPort; pq/views/prefs/plugin_prefs.h): the scan's
// folders (Add Folder… / Remove), Rescan with its progress, the failed files with their reason and Retry, and each
// plugin's "Always in a Window" flag.
//
// Browse… and Add Folder… open the folder picker (FileDialogs::chooseFolder). The location applies at once
// (Library::changeUserLibrary: the browser's User Library place re-points and re-indexes; saves go there) and the app
// keeps it in the settings file; the Samples Folder likewise (Library::changeSamplesFolder; shown: the default
// <User Library>\Samples until one is chosen); the Places list is the browser's added folders (Library::addPlace /
// removePlace).
//
// Every choice applies at once (as in Live): the port reopens the stream (stop → reopen → resume with the Program
// kept) and persists the settings. The window is a popover in the shell's overlay layer: closed, it does not exist
// (no widgets, no timers, no polling). Open, it polls the port's status and CPU load at 2 Hz on a timer, damaging
// only the readouts that changed; the CPU meter never wakes a stopped stream (the port reports the load of what is
// running, 0 when nothing is).
//
// UI thread only (the port's methods are UI-thread calls; the app marshals device work to its own thread).

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/widget.h"
#include "pq/views/prefs/plugin_prefs.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;

enum class AudioDriverType : uint8_t { Asio, WasapiShared, WasapiExclusive };
// "ASIO", "WASAPI (shared)", "WASAPI (exclusive)".
const char* audioDriverTypeName(AudioDriverType t) noexcept;
// The settings key: "asio", "wasapi-shared", "wasapi-exclusive"; parse returns false for anything else.
const char* audioDriverTypeKey(AudioDriverType t) noexcept;
bool parseAudioDriverType(std::string_view key, AudioDriverType& out) noexcept;

// One device in a list. `id` selects it in AudioSettings: a WASAPI endpoint id ("{0.0.0.00000000}.{…}"), an ASIO
// driver's registry name; "" = the system default output (WASAPI) / no input.
struct AudioDeviceEntry {
  std::string id;
  std::string name;
  uint32_t inputChannels = 0, outputChannels = 0;
  bool isDefault = false;
  bool operator==(const AudioDeviceEntry&) const = default;
};

// What a device can do, for the choosers (rates, buffer sizes, channel counts). Empty lists = unknown (the window
// then offers the common values).
struct AudioDeviceCaps {
  std::vector<uint32_t> sampleRates;
  std::vector<uint32_t> bufferSizes;
  uint32_t maxInputChannels = 0, maxOutputChannels = 2;
  bool hasControlPanel = false;  // ASIO: "Hardware Setup"
  bool operator==(const AudioDeviceCaps&) const = default;
};

// The user's audio settings (persisted by the app in its user settings file).
struct AudioSettings {
  AudioDriverType driver = AudioDriverType::WasapiShared;
  std::string outputDevice;  // id (see AudioDeviceEntry); ASIO: the driver (input and output)
  std::string inputDevice;   // WASAPI only: a capture endpoint id, "" = none
  std::string outputName, inputName;  // display names of the two (shown while the device is not connected)
  uint32_t sampleRate = 48000;
  uint32_t bufferFrames = 256;
  // T6.7b: no input count: the app opens the inputs the tracks use (max used input + 1, bounded by the device).
  uint32_t outputChannels = 2;  // the master plays on outputs 1/2; further outputs get silence
  // T5.10: where the browser's preview plays ("Cue Out"): 0 = with the master on outputs 1/2; k >= 1 = outputs 2k+1 /
  // 2k+2 (when the stream opens that many outputs; else 1/2).
  uint32_t cueOutput = 0;
  // MT.1: the engine's audio threads ("Audio Threads"): 0 = Auto (AudioThreadInfo::autoThreads), else 1 … maxThreads.
  // Applied when the stream (re)starts.
  uint32_t audioThreads = 0;
  // DO.1 ("Stream Copy"): a WASAPI output that gets a copy of the master while an ASIO or exclusive device plays it, for
  // programs that share the window with its sound (Discord, OBS); "" = off. Its display name.
  std::string streamCopy, streamCopyName;
  bool operator==(const AudioSettings&) const = default;
};

// MT.1: what the "Audio Threads" chooser offers (the app: engine::AudioWorkers::autoThreads / maxThreads).
struct AudioThreadInfo {
  uint32_t autoThreads = 1;
  uint32_t maxThreads = 1;
};

// VP.10: a port's MPE mode (engine/live_input.h "MPE"): Auto (zones once the controller sends its MPE Configuration
// Message), Off, On (the lower zone with 15 member channels).
enum class MidiMpe : uint8_t { Auto, Off, On };

// VP.11: the MTS-ESP master as Preferences → MIDI shows it (the app: app::MtsEspMaster, pq/app/mts_esp.h).
struct MtsEspState {
  bool available = false;        // LibMTS is installed (else the switch is greyed and `message` says why)
  bool enabled = false;          // the user's switch
  bool registered = false;       // pqdaw is the session's master
  bool canReinitialise = false;  // refused while LibMTS uses IPC: "Reinitialise" is offered
  int clients = 0;
  std::string message;
  bool operator==(const MtsEspState&) const = default;
};

// T6.4: one MIDI input port (Preferences → MIDI).
struct MidiPortEntry {
  std::string name;
  bool connected = false;        // the system shows it now (else: remembered, its settings were changed)
  bool track = false;            // "Track": its notes reach the tracks
  bool remote = false;           // "Remote" (AQ.15): its controllers move what they are mapped to, and can be learned
  float bendSemitones = 2.0f;    // pitch-bend range
  MidiMpe mpe = MidiMpe::Auto;   // VP.10
  bool operator==(const MidiPortEntry&) const = default;
};

// What is running now.
struct AudioStatus {
  enum class State : uint8_t {
    Opening,    // the device is being opened (asynchronously)
    Running,    // the stream runs
    Suspended,  // open, stream stopped while the engine is idle (it restarts on the next play / edit)
    NoDevice,   // no device could be opened (or the device was lost): the engine runs silently on a null device
  };
  State state = State::Opening;
  std::string deviceName;  // the device actually open
  std::string message;     // why there is no device, what changed (driver reset, rate followed), empty otherwise
  uint32_t sampleRate = 0, bufferFrames = 0, inputChannels = 0, outputChannels = 0;
  double inputLatencyMs = 0, outputLatencyMs = 0;  // as the driver reports them (+ our block FIFO, when used)
  uint64_t revision = 0;  // bumps on every change of the fields above
  bool operator==(const AudioStatus&) const = default;
};

// PX.1: one reader's place in the load counters (opaque to the views: the port fills it on every cpuLoad call).
struct CpuLoadCursor {
  uint64_t opens = ~0ull, callbacks = 0;
  double busyUs = 0.0;     // the stream's total callback time at the previous call
  double processUs = 0.0;  // the process's total CPU time (user + kernel, all threads) at the previous call
  int64_t atNs = 0;        // steady clock at the previous call; 0: none
};

// PX.1: the loads over one reader's interval, in percent.
struct CpuLoad {
  // Audio callback time / wall time: the share of each audio buffer period the engine spends computing it (Live's
  // meaning; the workers' parallel time is inside it, as the callback waits for them). < 0: no stream runs.
  double engine = -1.0;
  // The whole app's CPU time (every thread: UI, audio, workers, plugins) / (wall time × logical cores): Task Manager's
  // figure. < 0: unknown (no interval yet).
  double process = -1.0;
};

// AF.3: heavy tracks nobody touches play a render of themselves meanwhile (Preferences → Audio → CPU).
struct FlattenPrefs {
  bool on = false;
  float trackPercent = 0.3f;     // a track that costs this much of a core
  float projectPercent = 40.0f;  // the CPU meter's reading from which on more of them go, and sooner
  float diskGb = 2.0f;           // what the renders may take together (GiB)
  static constexpr float kTrackMin = 0.1f, kTrackMax = 10.0f, kProjectMin = 5.0f, kProjectMax = 95.0f, kDiskMin = 0.5f, kDiskMax = 100.0f;
  bool operator==(const FlattenPrefs&) const = default;
};

class AudioPrefsPort {
public:
  virtual ~AudioPrefsPort() = default;
  virtual std::vector<AudioDriverType> driverTypes() = 0;
  // Device lists of a driver type. The app caches them and refreshes on a hardware change (hot-plug).
  virtual std::vector<AudioDeviceEntry> outputDevices(AudioDriverType t) = 0;
  virtual std::vector<AudioDeviceEntry> inputDevices(AudioDriverType t) = 0;
  virtual AudioDeviceCaps capabilities(const AudioSettings& s) = 0;
  virtual AudioSettings settings() = 0;
  // Applies and persists `s`: reopens the stream (asynchronously; status() follows).
  virtual void apply(const AudioSettings& s) = 0;
  virtual AudioStatus status() = 0;
  // PX.1: the load since `reader`'s previous call (each reader keeps its own cursor, so the control-bar meter and the
  // Audio panel do not take each other's intervals). The first call with a fresh cursor, or the first after the stream
  // reopened, has no interval: engine reads 0. The window calls it at 2 Hz while open; the control-bar meter at 2 Hz
  // while the transport plays or engineAwake().
  virtual CpuLoad cpuLoad(CpuLoadCursor& reader) = 0;
  // PX.1: true while the engine processes (awake, or within ProjectLink::kSignalWakeSeconds of a key / MIDI note /
  // audition that wakes it); false while it sleeps (its callbacks are then near-free). An awake engine after a false
  // reading notifies view_change::kSignal (KB.3), which is what re-arms the meter. UI thread.
  virtual bool engineAwake() { return false; }
  // T5.4: streamed sample reads that came late (played silence) since the start: the control bar's disk indicator.
  virtual uint64_t diskUnderruns() { return 0; }
  // T6.x-fix-warp (M6 review H2): Complex clips that found no free stretcher and played as Tones meanwhile, since the
  // start: the CPU meter's info text names them.
  virtual uint64_t stretchFallbacks() { return 0; }
  // Test tone (Live's Test Tone / Tone Volume / Tone Frequency): a sine added to outputs 1/2 while on.
  virtual void setTestTone(bool on, float levelDb, float hz) = 0;
  virtual bool testTone() = 0;
  // ASIO "Hardware Setup": the driver's control panel.
  virtual bool openControlPanel() = 0;
  // MT.1: the Auto thread count and the most threads the chooser offers.
  virtual AudioThreadInfo audioThreads() { return {}; }
  // AF.3. setFlatten applies and saves at once. flattenBytes: the disk space the renders take (< 0: not known yet; the
  // first call has it counted). clearFlattened deletes them; a track that plays one goes live first.
  virtual FlattenPrefs flatten() { return {}; }
  virtual void setFlatten(const FlattenPrefs& p) { (void)p; }
  virtual int64_t flattenBytes() { return -1; }
  virtual void clearFlattened() {}
  // What cpuLoad().engine would be with every track running live; < 0 while no track plays its render.
  virtual double liveLoad() { return -1.0; }
  // Called on the UI thread whenever status or device lists changed (null removes it).
  virtual void setListener(const void* owner, std::function<void()> fn) = 0;
  // T6.4: MIDI input ports (connected and remembered); the strip's MIDI From chooser lists them too.
  virtual std::vector<MidiPortEntry> midiInputs() { return {}; }
  virtual void setMidiInput(const MidiPortEntry& to) { (void)to; }  // the settings of the port of that name
  // VP.11: the MTS-ESP master (Preferences → MIDI → MTS-ESP): its state, the switch (applied and saved at once) and
  // Reinitialise (after a refusal with canReinitialise).
  virtual MtsEspState mtsEsp() { return MtsEspState{.message = "MTS-ESP is not available here"}; }
  virtual void setMtsEsp(bool on) { (void)on; }
  virtual void reinitialiseMtsEsp() {}
};

// A scripted port: device lists, capabilities and a status set by the test or scene; apply() records the settings
// and reports them as running at once. Header-only behaviour, no devices.
class FakeAudioPrefsPort final : public AudioPrefsPort {
public:
  struct Driver {
    AudioDriverType type;
    std::vector<AudioDeviceEntry> outputs, inputs;
    AudioDeviceCaps caps;
  };
  std::vector<Driver> drivers;
  AudioSettings current;
  AudioStatus running;
  double load = 0.0;         // cpuLoad().engine (< 0: no stream)
  double processLoad = -1.0;  // PX.1: cpuLoad().process
  bool awake = false;         // PX.1: engineAwake()
  uint64_t fallbacks = 0;  // T6.x-fix-warp: stretchFallbacks()
  bool tone = false;
  float toneDb = -36.0f, toneHz = 440.0f;
  std::vector<AudioSettings> applied;  // every apply()
  std::vector<MidiPortEntry> midi;     // T6.4
  MtsEspState mts;                     // VP.11 (setMtsEsp: registered when available and not `mtsRefuse`)
  bool mtsRefuse = false;
  int mtsReinits = 0;
  FlattenPrefs flat;                   // AF.3
  int64_t flatBytes = 0;
  int flatClears = 0, flatSaves = 0;
  double live = -1.0;                  // liveLoad()
  AudioThreadInfo threads{4, 7};       // MT.1 (an 8-core machine)
  int panels = 0;
  std::function<void()> listener;

  std::vector<AudioDriverType> driverTypes() override {
    std::vector<AudioDriverType> v;
    for (const Driver& d : drivers) v.push_back(d.type);
    return v;
  }
  std::vector<AudioDeviceEntry> outputDevices(AudioDriverType t) override {
    const Driver* d = find(t);
    return d ? d->outputs : std::vector<AudioDeviceEntry>{};
  }
  std::vector<AudioDeviceEntry> inputDevices(AudioDriverType t) override {
    const Driver* d = find(t);
    return d ? d->inputs : std::vector<AudioDeviceEntry>{};
  }
  AudioDeviceCaps capabilities(const AudioSettings& s) override {
    const Driver* d = find(s.driver);
    return d ? d->caps : AudioDeviceCaps{};
  }
  AudioSettings settings() override { return current; }
  AudioThreadInfo audioThreads() override { return threads; }
  void apply(const AudioSettings& s) override {
    applied.push_back(s);
    current = s;
    running.state = AudioStatus::State::Running;
    running.sampleRate = s.sampleRate;
    running.bufferFrames = s.bufferFrames;
    running.outputChannels = s.outputChannels;
    ++running.revision;
    if (listener) listener();
  }
  AudioStatus status() override { return running; }
  CpuLoad cpuLoad(CpuLoadCursor& reader) override {
    ++reader.callbacks;  // counts this reader's calls (tests: per-reader state)
    return {load, processLoad};
  }
  bool engineAwake() override { return awake; }
  void setTestTone(bool on, float db, float hz) override {
    tone = on;
    toneDb = db;
    toneHz = hz;
  }
  bool testTone() override { return tone; }
  bool openControlPanel() override {
    ++panels;
    return true;
  }
  void setListener(const void* owner, std::function<void()> fn) override {
    if (!fn && owner != listenerOwner) return;
    listenerOwner = owner;
    listener = std::move(fn);
  }
  const void* listenerOwner = nullptr;
  std::vector<MidiPortEntry> midiInputs() override { return midi; }
  void setMidiInput(const MidiPortEntry& to) override {
    for (MidiPortEntry& m : midi)
      if (m.name == to.name) m = to;
    if (listener) listener();
  }

  FlattenPrefs flatten() override { return flat; }
  void setFlatten(const FlattenPrefs& p) override { flat = p, ++flatSaves; }
  int64_t flattenBytes() override { return flatBytes; }
  void clearFlattened() override { flatBytes = 0, ++flatClears; }
  double liveLoad() override { return live; }

  MtsEspState mtsEsp() override { return mts; }
  void setMtsEsp(bool on) override {
    mts.enabled = on;
    mts.registered = on && mts.available && !mtsRefuse;
    mts.message = on && mts.available && mtsRefuse ? "Another MTS-ESP master is active" : mts.available ? "" : mts.message;
    if (listener) listener();
  }
  void reinitialiseMtsEsp() override {
    ++mtsReinits;
    mtsRefuse = false;
    setMtsEsp(true);
  }

  const Driver* find(AudioDriverType t) const {
    for (const Driver& d : drivers)
      if (d.type == t) return &d;
    return nullptr;
  }
  // A Focusrite-like machine: an ASIO driver plus WASAPI endpoints (the preferences golden and tests).
  static FakeAudioPrefsPort studio();
  uint64_t stretchFallbacks() override { return fallbacks; }
};

// The window (see the file comment). Owned by the overlay layer while open.
// BR22.A: a floating window (ui::FloatingWindow): its title moves it, the app under it works, a press outside leaves it open.
class PreferencesWindow : public ui::FloatingWindow {
public:
  static constexpr float kWidth = 640.0f, kHeight = 595.0f;  // logical px: as opened, and the least
  // `ctx` null: the Audio tab only (no Library tab).
  explicit PreferencesWindow(AudioPrefsPort& port, ViewContext* ctx = nullptr);
  ~PreferencesWindow() override;
  // Starts the 2 Hz readout timer (openPreferences calls it once the window is in a tree).
  void startPolling();

  // The settings shown (what apply() received last, or the port's at open).
  const AudioSettings& shown() const noexcept { return shown_; }
  // Re-reads lists, capabilities and status from the port (the listener does this; tests call it directly).
  void refresh();
  // The current readouts (tests).
  const std::string& statusText() const;
  const std::string& latencyText() const;
  const std::string& cpuText() const;

  void onTimer(uint32_t id) override;
  ui::InfoText info() const override;

  // The controls (tests drive them like a user would).
  ui::Dropdown* driverChooser() const noexcept { return driver_; }
  ui::Dropdown* outputChooser() const noexcept { return output_; }
  ui::Dropdown* inputChooser() const noexcept { return input_; }
  ui::Dropdown* rateChooser() const noexcept { return rate_; }
  ui::Dropdown* bufferChooser() const noexcept { return buffer_; }
  ui::Dropdown* outputChannelsChooser() const noexcept { return outChannels_; }
  ui::Dropdown* cueChooser() const noexcept { return cue_; }  // T5.10
  ui::Dropdown* streamCopyChooser() const noexcept { return copy_; }  // DO.1
  ui::Dropdown* threadsChooser() const noexcept { return threads_; }  // MT.1
  ui::Toggle* toneToggle() const noexcept { return tone_; }
  ui::DragBox* toneVolume() const noexcept { return toneDb_; }
  ui::DragBox* toneFrequency() const noexcept { return toneHz_; }
  ui::Button* hardwareSetup() const noexcept { return panel_; }
  // AF.3: Flatten heavy tracks in the background, its two thresholds, the disk space, what is used, Clear.
  ui::Toggle* flattenToggle() const noexcept { return flatten_; }
  ui::DragBox* flattenTrack() const noexcept { return flattenTrack_; }
  ui::DragBox* flattenProject() const noexcept { return flattenProject_; }
  ui::DragBox* flattenDisk() const noexcept { return flattenDisk_; }
  ui::Button* flattenClear() const noexcept { return flattenClear_; }
  const std::string& flattenUsedText() const;

  // T5.x-library-prefs: the tabs (0 Audio, 1 Library, 2 MIDI: T6.4) and the Library tab's controls (null without a
  // context).
  // Warp: T6.8, Record: T6.7b, Display: OP.2, Project: OS.1 (with a context)
  enum class Tab : uint8_t { Audio, Library, Midi, Warp, Record, Display, Plugins, Project };
  void showTab(Tab t);
  Tab tab() const noexcept { return tab_; }
  ui::Button* browseUserLibrary() const noexcept { return browse_; }
  ui::Button* browseSamplesFolder() const noexcept { return browseSamples_; }  // T5.x-samples-folder
  const std::string& samplesFolderText() const;
  ui::Button* browseSongsFolder() const noexcept { return browseSongs_; }  // SS.1 (null: a context without a SongSpace)
  ui::Button* addFolder() const noexcept { return addFolder_; }
  ui::Button* removeFolder() const noexcept { return removeFolder_; }
  const std::string& userLibraryText() const;
  // T6.4: the MIDI tab's rows (one per port of AudioPrefsPort::midiInputs, rebuilt by refresh()).
  struct MidiRow {
    std::string name;
    ui::Toggle* track = nullptr;
    ui::Toggle* remote = nullptr;  // AQ.15
    ui::Dropdown* bend = nullptr;
    ui::Dropdown* mpe = nullptr;  // VP.10: Auto | Off | On
  };
  const std::vector<MidiRow>& midiRows() const noexcept { return midiRows_; }
  // T6.8: the Warp tab's controls (null without a context).
  ui::Toggle* autoWarpToggle() const noexcept { return autoWarp_; }
  ui::Dropdown* defaultWarpChooser() const noexcept { return defaultWarp_; }
  // T6.7b: the Record tab's offset box (ms; null without a context).
  ui::DragBox* recordOffsetBox() const noexcept { return recordOffset_; }
  ui::Toggle* autosaveToggle() const noexcept { return autosave_; }  // AS.1
  // OP.2: the Display tab's rate cells, one per ViewPrefs::kReadoutRates (30 Hz, 60 Hz; null without a context).
  ui::Toggle* readoutRateCell(size_t i) const noexcept { return i < 2 ? readoutRate_[i] : nullptr; }
  // PR.1: the Display tab's Clip Editor cells: 0 Docked, 1 Floating (null without a context).
  ui::Toggle* clipEditorCell(size_t i) const noexcept { return i < 2 ? clipEditor_[i] : nullptr; }
  ui::Toggle* sampleEditorCell(size_t i) const noexcept { return i < 2 ? sampleEditor_[i] : nullptr; }  // ZW.1
  // CW.1: the Circuit cells: 0 In place, 1 Floating (null without a context).
  ui::Toggle* circuitCell(size_t i) const noexcept { return i < kCircuitModes ? circuit_[i] : nullptr; }
  // TH.1: the Display tab's Theme chooser (themePresets order; null without a context).
  ui::Dropdown* themeChooser() const noexcept { return theme_; }
  // BR20.E: the parts: Palette (themePresets order), a style part's chooser (Knob, Cable, Frame, Background: its values
  // in the enum's order; null for the Extras parts) and an Extras cell (Device, Readout, Collapsed, Trim; null for the
  // others).
  ui::Dropdown* paletteChooser() const noexcept { return palette_; }
  ui::Dropdown* styleChooser(ui::ThemeStylePart p) const noexcept { return styleChooser_[static_cast<size_t>(p)]; }
  ui::Toggle* extraCell(ui::ThemeStylePart p) const noexcept { return extraCell_[static_cast<size_t>(p)]; }
  // OS.1: the Project tab's Feedback-Loop Oversampling chooser (doc::kLoopOversampleChoices order: Off, ×2 … ×16;
  // null without a context). It shows the open project's setting and dispatches doc::SetLoopOversample.
  ui::Dropdown* loopOversampleChooser() const noexcept { return loopOversample_; }
  ui::Dropdown* macroPresetChooser() const noexcept { return macroPreset_; }  // T8.1 (the MIDI tab)
  // VP.11 (the MIDI tab): the MTS-ESP master switch (greyed while LibMTS is missing), Reinitialise (shown after a
  // refusal it can fix), the status line, and (with a context) the project's source chooser: "Default tuning", then
  // the MIDI tracks in document order.
  ui::Toggle* mtsMasterToggle() const noexcept { return mtsMaster_; }
  ui::Button* mtsReinitialise() const noexcept { return mtsReinit_; }
  const std::string& mtsStatusText() const;
  ui::Dropdown* mtsSourceChooser() const noexcept { return mtsSource_; }
  // The selected row of the Places list (-1 none).
  int32_t selectedFolder() const noexcept;
  void selectFolder(int32_t row);
  // VP.7: the Plugins tab's parts (null without a PluginScanPort). Each list is one control: rowRect / actionRect (its
  // Retry button, its check box) in device px of the visible row i.
  ui::Widget* pluginFolderList() const noexcept { return pluginFolders_; }
  ui::Widget* pluginFailedList() const noexcept { return pluginFailed_; }
  ui::Widget* pluginList() const noexcept { return pluginList_; }
  ui::Button* pluginAddFolder() const noexcept { return pluginAdd_; }
  ui::Button* pluginRemoveFolder() const noexcept { return pluginRemove_; }
  ui::Button* pluginRescan() const noexcept { return pluginRescan_; }
  const std::string& pluginScanText() const;
  static ui::IRect pluginListRow(const ui::Widget& list, int32_t i);     // device px; empty: scrolled out
  static ui::IRect pluginListAction(const ui::Widget& list, int32_t i);  // its Retry / check box
  const PluginScanState& pluginsShown() const noexcept { return pluginsShown_; }
  void updatePlugins(bool force = false);

  static constexpr uint32_t kPollTimer = 1;
  static constexpr double kPollSeconds = 0.5;

private:
  void rebuildChoosers();
  void updateReadouts(bool force);
  void choose(AudioSettings s);
  void sendTone();
  void sendFlatten();    // AF.3
  void updateFlatten();
  void buildLibraryTab(ui::Widget& body);
  void updateLibrary();
  void buildPluginsTab(ui::Widget& body);  // VP.7 (plugin_prefs.cpp)
  void buildMidiTab(ui::Widget& body);
  void updateMidi();
  void updateMts();  // VP.11
  void buildWarpTab(ui::Widget& body);  // T6.8
  void updateWarp();
  void buildRecordTab(ui::Widget& body);  // T6.7b
  void updateRecord();
  void buildDisplayTab(ui::Widget& body);  // OP.2
  void updateDisplay();
  void buildProjectTab(ui::Widget& body);  // OS.1
  void updateProject();

  AudioPrefsPort& port_;
  AudioSettings shown_;
  AudioDeviceCaps caps_;
  AudioStatus status_;
  std::vector<AudioDriverType> drivers_;
  std::vector<AudioDeviceEntry> outputs_, inputs_;
  std::vector<uint32_t> rates_, buffers_, outCounts_;
  ui::Dropdown *driver_ = nullptr, *output_ = nullptr, *input_ = nullptr, *rate_ = nullptr, *buffer_ = nullptr,
               *outChannels_ = nullptr, *cue_ = nullptr, *threads_ = nullptr,
               *copy_ = nullptr;
  ui::Widget* copyRow_ = nullptr;  // DO.1
  std::vector<AudioDeviceEntry> copies_;
  ui::Widget *outputRow_ = nullptr, *inputRow_ = nullptr, *panelRow_ = nullptr;
  ui::Label *outputLabel_ = nullptr, *statusLabel_ = nullptr, *latency_ = nullptr, *cpu_ = nullptr;
  CpuLoadCursor cpuCursor_;  // PX.1
  ui::Button* panel_ = nullptr;
  ui::Toggle* tone_ = nullptr;
  ui::DragBox *toneDb_ = nullptr, *toneHz_ = nullptr;
  ui::Toggle* flatten_ = nullptr;  // AF.3
  ui::DragBox *flattenTrack_ = nullptr, *flattenProject_ = nullptr, *flattenDisk_ = nullptr;
  ui::Label* flattenUsed_ = nullptr;
  ui::Button* flattenClear_ = nullptr;
  ViewContext* ctx_ = nullptr;
  Tab tab_ = Tab::Audio;
  ui::Widget *tabs_ = nullptr, *audioPage_ = nullptr, *libraryPage_ = nullptr;
  ui::Label *audioTab_ = nullptr, *libraryTab_ = nullptr, *userLibrary_ = nullptr, *samplesFolder_ = nullptr, *songsFolder_ = nullptr;
  ui::Button *browse_ = nullptr, *browseSamples_ = nullptr, *browseSongs_ = nullptr, *addFolder_ = nullptr, *removeFolder_ = nullptr;
  ui::Widget* folderList_ = nullptr;
  ui::Label* midiTab_ = nullptr;          // T6.4
  ui::Widget *midiPage_ = nullptr, *midiList_ = nullptr;
  std::vector<MidiPortEntry> midiShown_;
  std::vector<MidiRow> midiRows_;
  ui::Label* warpTab_ = nullptr;  // T6.8
  ui::Widget* warpPage_ = nullptr;
  ui::Toggle* autoWarp_ = nullptr;
  ui::Dropdown* defaultWarp_ = nullptr;
  ui::Label* recordTab_ = nullptr;  // T6.7b
  ui::Widget* recordPage_ = nullptr;
  ui::DragBox* recordOffset_ = nullptr;
  ui::Toggle* autosave_ = nullptr;  // AS.1
  ui::Label* displayTab_ = nullptr;  // OP.2
  ui::Widget* displayPage_ = nullptr;
  ui::Toggle* readoutRate_[2] = {nullptr, nullptr};
  ui::Toggle* clipEditor_[2] = {nullptr, nullptr};  // PR.1
  ui::Toggle* sampleEditor_[2] = {nullptr, nullptr};  // ZW.1
  ui::Toggle* circuit_[kCircuitModes] = {};         // CW.1, CI.1
  ui::Dropdown* theme_ = nullptr;  // TH.1
  ui::Dropdown* palette_ = nullptr;  // BR20.E
  std::array<ui::Dropdown*, ui::kThemeStyleParts> styleChooser_{};
  std::array<ui::Toggle*, ui::kThemeStyleParts> extraCell_{};
  std::string presetStyleOf_;  // the preset whose style presetStyle_ holds (loaded once per preset)
  std::array<uint8_t, ui::kThemeStyleParts> presetStyle_{};
  void setStylePart(ui::ThemeStylePart part, uint8_t value);
  ui::Label* projectTab_ = nullptr;  // OS.1
  ui::Widget* projectPage_ = nullptr;
  ui::Dropdown* loopOversample_ = nullptr;
  ui::Dropdown* macroPreset_ = nullptr;      // T8.1: macro mode's key preset (ViewPrefs::macroPreset)
  std::vector<std::string> macroPresets_;    // the ids in assets/macro, as listed
  ui::Label* pluginsTab_ = nullptr;          // VP.7
  ui::Widget *pluginsPage_ = nullptr, *pluginFolders_ = nullptr, *pluginFailed_ = nullptr, *pluginList_ = nullptr;
  ui::Button *pluginAdd_ = nullptr, *pluginRemove_ = nullptr, *pluginRescan_ = nullptr;
  ui::Label* pluginStatus_ = nullptr;
  PluginScanState pluginsShown_;
  uint64_t pluginsRev_ = 0;
  bool pluginsScanning_ = false;
  ui::Toggle* mtsMaster_ = nullptr;          // VP.11
  ui::Button* mtsReinit_ = nullptr;
  ui::Label* mtsStatus_ = nullptr;
  ui::Dropdown* mtsSource_ = nullptr;
  std::vector<doc::TrackId> mtsSources_;     // the chooser's items after "Default tuning"
  ViewContext::Subscription librarySub_;
  uint32_t timer_ = 0;
  std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
  ui::Widget* body_ = nullptr;  // everything under the title bar
  void arrangeBody(ui::LayoutPass& pass, const ui::IRect& body) override;
};

// Opens the window centred in `from`'s overlay layer (one at a time: an open one is returned as it is). nullptr
// without an overlay layer.
PreferencesWindow* openPreferences(ui::Widget& from, AudioPrefsPort& port, ViewContext* ctx = nullptr);
PreferencesWindow* openPreferencesWindow(const ui::Widget& w);  // the open one, if any
// Installs the app.preferences action handler (Ctrl+,): opens the window over ctx.audioPrefs() (disabled while the
// context has no port). One line in installDefaultContent.
void installPreferences(Shell& shell);

}  // namespace pq::views
