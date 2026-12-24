#pragma once

// The audio device manager (T3.18, QUESTIONS Q12): the app's side of the preferences window
// (views::AudioPrefsPort). It owns the AudioOutput, keeps the user's AudioSettings (loaded from and saved to the
// user settings file, pq/app/user_settings.h), turns them into an OutputConfig and keeps the engine's sample rate
// equal to the device's:
//
//   apply(s), same rate     AudioOutput::reconfigure: stop → close → open → start on the output's control thread;
//                           the engine, its Program and its state are untouched (playback goes on after the gap)
//   apply(s), other rate    AudioOutput::close (blocking) → ProjectLink::setSampleRate (engine + compiler rebuilt
//                           at the new rate, the document compiled again, the transport kept) → rebind → reconfigure
//   a driver that changed its rate on its own (ASIO sampleRateDidChange, a control panel), or refused ours: the
//                           output reports rateMismatch (and plays silence); poll() then follows the device's rate
//                           the same way and saves it
//   hot-plug                the output reopens a lost device or falls back to silence; a hardware change marks the
//                           device lists stale (re-enumerated the next time the window asks)
//   inputs (T6.7b)          the stream opens the inputs the tracks use (ProjectLink::usedAudioInputs: max used input
//                           + 1), bounded by the device (ASIO: the open driver's inputs; WASAPI: the capture endpoint's
//                           channels; none without an input device). A change reopens the stream — never while a
//                           recording session runs (the link reports again when it ends). The device's input count
//                           goes to the link (setAvailableInputs) for the strips' input chooser.
//
// Threads: everything here runs on the UI thread. The output notifies from its own threads through the hook given
// to setUiNotify (the app posts an SDL event); the UI thread then calls poll().

#include <chrono>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "pq/app/audio_output.h"
#include "pq/app/cli.h"
#include "pq/app/project_link.h"
#include "pq/engine/asio_device.h"
#include "pq/views/prefs/audio_prefs.h"

namespace pq::app {

class MidiInputService;
class MtsEspMaster;

struct ManagerHooks {
  DeviceFactory factory;  // devices for the stream (and for WASAPI enumeration, through create(Backend::Wasapi))
  // Device lists per backend (null: a fresh device's enumerate()); ASIO driver names (null: the registry).
  std::function<Result<std::vector<engine::DeviceInfo>>(engine::Backend)> enumerate;
  std::function<std::vector<engine::AsioDriverEntry>()> asioDrivers;
  std::string settingsPath;  // empty: userSettingsPath()
  bool persist = true;       // false: never write the settings file
};

class AudioDeviceManager final : public views::AudioPrefsPort {
public:
  // The settings to start with: the user settings file, then the command line's device flags on top (--asio /
  // --backend, --device, --exclusive, --buffer, --rate) for this run. `warnings` gets the settings file's.
  static views::AudioSettings startupSettings(const CliOptions& o, const std::string& path,
                                              std::vector<std::string>* warnings = nullptr);
  // The output configuration for `s` (rate = s.sampleRate). `deviceIndex`: a numeric --device id, if any.
  // `inputs`: the input channels to open (WASAPI: only with an input device).
  static OutputConfig outputConfigFor(const views::AudioSettings& s, uint32_t deviceIndex = engine::kDefaultDevice,
                                      uint32_t inputs = 0);

  // Starts the output on `link`'s engine (which must already run at initial.sampleRate). `link` must outlive the
  // manager, or its place in it (retarget).
  AudioDeviceManager(ProjectLink& link, const views::AudioSettings& initial, ManagerHooks hooks = {},
                     uint32_t cliDeviceIndex = engine::kDefaultDevice);
  ~AudioDeviceManager() override;

  // How the output's notifications reach the UI thread (any thread calls fn; it must post, not work).
  void setUiNotify(void (*fn)(void*), void* user);
  // UI thread, after a notification (or periodically in tests): follows a device rate change, refreshes stale device
  // lists, tells the window. Returns true when something changed.
  bool poll();

  AudioOutput& output() noexcept { return *output_; }
  ProjectLink& link() noexcept { return *link_; }
  // TB.5: the window shows another project: the output, the tuning master and the input use follow `next` from now on,
  // without a driver restart (AudioOutput::swapEngine; output().waitSwapped() then tells when the last link's engine is
  // free). `next` must not be parked. Its engine is rebuilt first when the device settings changed while it was in the
  // background. `backgroundInputs`: the inputs the other projects use: the stream opens enough for every project, so
  // that a switch does not reopen it. Call it again with the same link when only those changed.
  void retarget(ProjectLink& next, uint32_t backgroundInputs);
  uint64_t rateChanges() const noexcept { return rateChanges_; }
  uint64_t engineRebuilds() const noexcept { return engineRebuilds_; }  // PX.8: rate or engine-block changes
  const std::string& lastError() const noexcept { return lastError_; }

  // ---- views::AudioPrefsPort (UI thread) ----
  std::vector<views::AudioDriverType> driverTypes() override;
  std::vector<views::AudioDeviceEntry> outputDevices(views::AudioDriverType t) override;
  std::vector<views::AudioDeviceEntry> inputDevices(views::AudioDriverType t) override;
  views::AudioDeviceCaps capabilities(const views::AudioSettings& s) override;
  views::AudioSettings settings() override { return settings_; }
  void apply(const views::AudioSettings& s) override;
  views::AudioStatus status() override;
  views::CpuLoad cpuLoad(views::CpuLoadCursor& reader) override;  // PX.1: per reader
  bool engineAwake() override;                                     // PX.1: ProjectLink::modulationLive
  // PF.9: the running stream's callback statistics since it opened (the bug report's "audio callbacks" line).
  engine::CallbackStats::Snapshot callbackStats() const { return output_->callbackStats(); }
  // PF.9b: the resident working-set minimum the output holds (the bug report's memory line).
  ResidentMemory::State resident() const noexcept { return output_->resident(); }
  uint64_t diskUnderruns() override;  // T5.4: the link's sample pool
  uint64_t stretchFallbacks() override;  // T6.x-fix-warp: the link's clip player
  void setTestTone(bool on, float levelDb, float hz) override;
  bool testTone() override { return output_->testTone(); }
  bool openControlPanel() override;
  views::AudioThreadInfo audioThreads() override;  // MT.1
  void setListener(const void* owner, std::function<void()> fn) override {
    if (!fn && owner != listenerOwner_) return;
    listenerOwner_ = owner;
    listener_ = std::move(fn);
  }
  // T6.4: MIDI input ports (Preferences → MIDI), through the app's MidiInputService (none: no ports). A hardware change
  // re-enumerates them too.
  void setMidi(MidiInputService* midi) noexcept { midi_ = midi; }
  std::vector<views::MidiPortEntry> midiInputs() override;
  void setMidiInput(const views::MidiPortEntry& to) override;
  // VP.11: the MTS-ESP master (Preferences → MIDI → MTS-ESP; pq/app/mts_esp.h). setMtsEsp(master) attaches it (null:
  // detaches, disabling it): its switch is read from the settings file ("mtsEsp"), and when on it registers now; the
  // link republishes its tables on every change of the registration.
  void setMtsEsp(MtsEspMaster* master);
  views::MtsEspState mtsEsp() override;
  void setMtsEsp(bool on) override;
  void reinitialiseMtsEsp() override;
  // AF.3: read from the settings file at the start and given to the link, which reads the CPU meter's figure here.
  views::FlattenPrefs flatten() override { return flatten_; }
  void setFlatten(const views::FlattenPrefs& p) override;
  int64_t flattenBytes() override;
  void clearFlattened() override { link_->clearSleepRenders(); }
  double liveLoad() override { return link_->awakeLoad(); }

  // T6.7b: the inputs the stream should open now (the link's used count, bounded by the device when it is known), and
  // the device's input channels (0 unknown / none).
  uint32_t wantedInputs();
  uint32_t deviceInputs();

private:
  static void onOutput(void* self);
  void onInputUse();  // T6.7b: the link's used inputs changed (or a session ended)
  void open(const views::AudioSettings& s);  // rate change if needed, then reconfigure
  const std::vector<engine::DeviceInfo>& devices(engine::Backend b);
  void save();
  void applyStreamCopy();  // DO.1: the copy settings_ ask for, at the engine's rate

  ProjectLink* link_;  // the project the output plays
  uint32_t backgroundInputs_ = 0;  // TB.5
  ManagerHooks hooks_;
  views::AudioSettings settings_;
  uint32_t cliDeviceIndex_;
  std::unique_ptr<AudioOutput> output_;
  MidiInputService* midi_ = nullptr;  // T6.4
  MtsEspMaster* mts_ = nullptr;       // VP.11
  bool mtsOn_ = false;
  views::FlattenPrefs flatten_;       // AF.3
  views::CpuLoadCursor flattenCursor_;
  bool flattenCounted_ = false;
  void applyFlatten();
  std::function<void()> listener_;
  const void* listenerOwner_ = nullptr;
  // Set on the UI thread while the output's threads may already call onOutput (T3.17-fix1, M3 review L12).
  std::mutex notifyMutex_;
  void (*uiNotify_)(void*) = nullptr;
  void* uiNotifyUser_ = nullptr;
  std::map<engine::Backend, std::vector<engine::DeviceInfo>> deviceCache_;
  std::optional<std::vector<engine::AsioDriverEntry>> asioCache_;
  uint64_t seenHardware_ = 0, seenRevision_ = 0;
  uint64_t rateChanges_ = 0;
  uint64_t engineRebuilds_ = 0;  // PX.8: rate or block changes that rebuilt the engine
  // PX.8: the buffer asked for at the last stream seen, and the one the stream ran (0: none yet).
  uint32_t bufferAsked_ = 0, bufferGot_ = 0;
  std::string lastError_;
  bool opening_ = false;
  uint32_t requestedInputs_ = 0;  // T6.7b: wantedInputs() at the last open (what was asked for)  // T6.7b: inside open() (a link callback during a rate change does not reopen)
};

}  // namespace pq::app
