// The audio device manager (T3.18): pq/app/audio_manager.h describes it.
#include "pq/app/audio_manager.h"

#include <windows.h>  // PX.1: GetProcessTimes

#include "pq/app/mts_esp.h"
#include "pq/app/midi_input.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

#include "pq/app/user_settings.h"

namespace pq::app {

using views::AudioDriverType;

namespace {

engine::Backend backendOf(AudioDriverType t) {
  return t == AudioDriverType::Asio ? engine::Backend::Asio : engine::Backend::Wasapi;
}

uint32_t engineRate(ProjectLink& link) { return static_cast<uint32_t>(std::lround(link.engine().config().sampleRate)); }

void addUnique(std::vector<uint32_t>& v, uint32_t x) {
  if (x != 0 && std::find(v.begin(), v.end(), x) == v.end()) v.push_back(x);
}

// Valid ASIO buffer sizes from getBufferSize's answer (asioChooseBufferFrames' rules), at most ~24 of them.
std::vector<uint32_t> asioBufferSizes(const engine::DeviceInfo& d) {
  std::vector<uint32_t> v;
  const int32_t mn = d.minBufferFrames, mx = d.maxBufferFrames, g = d.bufferGranularity;
  if (mn <= 0 || mx < mn) {
    addUnique(v, static_cast<uint32_t>(std::max(0, d.preferredBufferFrames)));
    return v;
  }
  if (g == -1) {
    for (int64_t n = 1; n <= mx; n *= 2)
      if (n >= mn) v.push_back(static_cast<uint32_t>(n));
  } else if (g > 0) {
    const int64_t step = std::max<int64_t>(g, (static_cast<int64_t>(mx) - mn) / 23 / g * g);
    for (int64_t n = mn; n <= mx && v.size() < 24; n += step) v.push_back(static_cast<uint32_t>(n));
  }
  addUnique(v, static_cast<uint32_t>(std::max(0, d.preferredBufferFrames)));
  std::sort(v.begin(), v.end());
  return v;
}

}  // namespace

views::AudioSettings AudioDeviceManager::startupSettings(const CliOptions& o, const std::string& path,
                                                         std::vector<std::string>* warnings) {
  views::AudioSettings s;
  if (auto loaded = loadAudioSettings(path); loaded.ok()) {
    s = loaded->settings;
    if (warnings) *warnings = loaded->warnings;
  } else if (loaded.error().code != ErrorCode::NotFound && warnings) {
    warnings->push_back(loaded.error().message);
  }
  // Command-line device flags win for this run.
  if (o.asio) {
    if (s.driver != AudioDriverType::Asio) s.outputDevice.clear();
    s.driver = AudioDriverType::Asio;
    if (!o.deviceEndpoint.empty()) s.outputDevice = s.outputName = o.deviceEndpoint;
  } else if (o.backendGiven || o.exclusive || (!o.deviceEndpoint.empty() && o.deviceEndpoint.front() == '{')) {
    if (s.driver == AudioDriverType::Asio) s.outputDevice.clear();
    s.driver = o.exclusive ? AudioDriverType::WasapiExclusive : AudioDriverType::WasapiShared;
    if (!o.deviceEndpoint.empty()) s.outputDevice = o.deviceEndpoint;
  }
  if (o.device != engine::kDefaultDevice) s.outputDevice.clear();  // a numeric id (cliDeviceIndex)
  if (o.bufferGiven) s.bufferFrames = o.bufferFrames;
  if (o.rateGiven) s.sampleRate = o.sampleRate;
  return s;
}

OutputConfig AudioDeviceManager::outputConfigFor(const views::AudioSettings& s, uint32_t deviceIndex, uint32_t inputs) {
  OutputConfig c;
  c.backend = backendOf(s.driver);
  c.shareMode = s.driver == AudioDriverType::WasapiExclusive ? engine::ShareMode::Exclusive : engine::ShareMode::Shared;
  c.device = s.outputDevice;
  c.deviceIndex = s.outputDevice.empty() ? deviceIndex : engine::kDefaultDevice;
  c.sampleRate = s.sampleRate;
  c.bufferFrames = s.bufferFrames;
  const bool asio = s.driver == AudioDriverType::Asio;
  c.inputDevice = asio ? std::string() : s.inputDevice;
  c.inputChannels = asio || !s.inputDevice.empty() ? inputs : 0;
  c.outputChannels = std::max(s.outputChannels, 1u);
  c.audioThreads = s.audioThreads;  // MT.1
  return c;
}

AudioDeviceManager::AudioDeviceManager(ProjectLink& link, const views::AudioSettings& initial, ManagerHooks hooks,
                                       uint32_t cliDeviceIndex)
    : link_(&link), hooks_(std::move(hooks)), settings_(initial), cliDeviceIndex_(cliDeviceIndex) {
  OutputConfig c = outputConfigFor(settings_, cliDeviceIndex_, wantedInputs());
  requestedInputs_ = wantedInputs();
  c.sampleRate = engineRate(*link_);
  settings_.sampleRate = c.sampleRate;
  // PX.8: the images for the buffer asked for, before the first open (the app's link is usually made at it already).
  if (const uint32_t block = deviceImageBlock(settings_.bufferFrames); block != link_->config().blockFrames) {
    if (Status st = link_->setBlockFrames(block); !st.ok()) {
      lastError_ = st.error().message;
      std::fprintf(stderr, "pqdaw: audio: %s\n", lastError_.c_str());
    } else {
      ++engineRebuilds_;
    }
  }
  output_ = std::make_unique<AudioOutput>(link_->engine(), c, hooks_.factory);
  output_->setCuePair(settings_.cueOutput);
  output_->setNotify(&AudioDeviceManager::onOutput, this);
  applyStreamCopy();
  link_->setInputUseListener([this] { onInputUse(); });  // T6.7b
  if (hooks_.persist) flatten_ = loadFlattenPrefs(hooks_.settingsPath.empty() ? userSettingsPath() : hooks_.settingsPath);
  applyFlatten();
}

AudioDeviceManager::~AudioDeviceManager() {
  link_->setInputUseListener({});
  link_->setEngineLoad({});  // AF.3
  output_->setNotify(nullptr, nullptr);
  output_.reset();
}

void AudioDeviceManager::setUiNotify(void (*fn)(void*), void* user) {
  std::lock_guard lock(notifyMutex_);
  uiNotify_ = fn;
  uiNotifyUser_ = user;
}

void AudioDeviceManager::onOutput(void* self) {  // the output's threads (never the audio thread)
  auto& m = *static_cast<AudioDeviceManager*>(self);
  std::lock_guard lock(m.notifyMutex_);
  if (m.uiNotify_) m.uiNotify_(m.uiNotifyUser_);
}

// ---- T6.7b: inputs ----------------------------------------------------------------------------------------------

uint32_t AudioDeviceManager::deviceInputs() {
  // What the open stream's input device has (ASIO: the driver's inputs; WASAPI: the capture endpoint's channels), known
  // once a stream of this backend opened. No device enumeration here (WASAPI's probes every format).
  if (!output_ || (settings_.driver != AudioDriverType::Asio && settings_.inputDevice.empty())) return 0;
  const OutputStatus st = output_->status();
  const bool asio = settings_.driver == AudioDriverType::Asio;
  if (st.state == OutputStatus::State::Fallback || st.state == OutputStatus::State::Closed) return 0;
  if ((st.stream.backend == engine::Backend::Asio) != asio) return 0;
  return std::min(st.stream.inputDeviceChannels, engine::kMaxChannels);
}

uint32_t AudioDeviceManager::wantedInputs() {
  const uint32_t used = std::min(std::max(link_->usedAudioInputs(), backgroundInputs_), engine::kMaxChannels);
  if (settings_.driver != AudioDriverType::Asio && settings_.inputDevice.empty()) return 0;
  const uint32_t have = deviceInputs();
  return have > 0 ? std::min(used, have) : used;  // unknown: the device bounds it when it opens
}

void AudioDeviceManager::onInputUse() {  // UI thread (the link's syncRecordInputs / end of a session)
  if (opening_ || link_->recordingActive()) return;
  const uint32_t want = wantedInputs();
  if (want == requestedInputs_) return;  // (the output's config() follows a reconfigure asynchronously)
  std::printf("pqdaw: audio: the tracks use %u input%s: reopening\n", want, want == 1 ? "" : "s");
  open(settings_);
}

bool AudioDeviceManager::poll() {
  const OutputStatus st = output_->status();
  bool changed = st.revision != seenRevision_;
  seenRevision_ = st.revision;
  if (st.hardwareChanges != seenHardware_) {
    seenHardware_ = st.hardwareChanges;
    deviceCache_.clear();
    asioCache_.reset();
    if (midi_ != nullptr) midi_->refresh();  // T6.4: a USB controller came or went
    changed = true;
  }
  // The device runs at another rate than the engine (an ASIO driver changed its clock, or kept its own): follow it.
  if (st.rateMismatch && st.stream.sampleRate >= 8000 && st.stream.sampleRate != engineRate(*link_) &&
      st.state != OutputStatus::State::Opening) {
    char msg[128];
    std::snprintf(msg, sizeof msg, "the device runs at %u Hz: the engine follows", st.stream.sampleRate);
    lastError_ = msg;
    std::printf("pqdaw: audio: %s\n", msg);
    settings_.sampleRate = st.stream.sampleRate;
    open(settings_);
    save();
    changed = true;
  }
  // PX.8: the stream runs a buffer whose engine block wants images of another block than the engine's (the driver's
  // own buffer, a fallback to the null device): rebuild at it and reopen, once per buffer seen.
  if ((st.state == OutputStatus::State::Running || st.state == OutputStatus::State::Suspended ||
       st.state == OutputStatus::State::Fallback) && st.stream.bufferFrames != 0 && !st.rateMismatch) {
    const bool seen = bufferAsked_ == settings_.bufferFrames && bufferGot_ == st.stream.bufferFrames;
    bufferAsked_ = settings_.bufferFrames;
    bufferGot_ = st.stream.bufferFrames;
    if (!seen && deviceImageBlock(bufferGot_) != link_->config().blockFrames) {
      std::printf("pqdaw: audio: the device runs %u-frame buffers: the engine follows (%u-frame images)\n", bufferGot_,
                  deviceImageBlock(bufferGot_));
      open(settings_);
      changed = true;
    }
  }
  if (changed) {  // T6.7b: the strips list the device's inputs; a bound learnt from the opened driver may differ
    link_->setAvailableInputs(std::max(deviceInputs(), st.stream.inputChannels));
    onInputUse();
  }
  if (changed && listener_) listener_();
  return changed;
}

void AudioDeviceManager::retarget(ProjectLink& next, uint32_t backgroundInputs) {  // TB.5, UI thread
  backgroundInputs_ = backgroundInputs;
  if (&next == link_) {
    onInputUse();
    return;
  }
  ProjectLink& old = *link_;
  old.setInputUseListener({});
  old.setEngineLoad({});
  // The rate or the buffer changed while this project was in the background.
  if (engineRate(next) != engineRate(old) || next.config().blockFrames != old.config().blockFrames) {
    output_->waitSwapped();  // (its engine goes: a swap away from it is over first)
    if (Status st = next.setEngine(engineRate(old), old.config().blockFrames); !st.ok()) {  // (the output reopens for it)
      lastError_ = st.error().message;
      std::fprintf(stderr, "pqdaw: audio: %s\n", lastError_.c_str());
    } else {
      ++engineRebuilds_;
    }
  }
  link_ = &next;
  settings_.sampleRate = engineRate(next);
  next.setAvailableInputs(std::max(deviceInputs(), output_->status().stream.inputChannels));
  output_->swapEngine(next.engine());
  if (mts_ != nullptr) {
    old.setMtsMaster(nullptr);
    mts_->setOutput(next.mtsOutput());
    next.setMtsMaster(mts_);
  }
  next.setInputUseListener([this] { onInputUse(); });
  flattenCounted_ = false;  // AF.3: (each link counts the folder for itself)
  applyFlatten();
  onInputUse();
  if (listener_) listener_();
}

std::vector<views::MidiPortEntry> AudioDeviceManager::midiInputs() {  // T6.4
  return midi_ != nullptr ? midi_->ports() : std::vector<views::MidiPortEntry>{};
}

void AudioDeviceManager::setMidiInput(const views::MidiPortEntry& to) {
  if (midi_ == nullptr) return;
  midi_->setPort({to.name, to.track, to.remote, to.bendSemitones, to.mpe});
  if (listener_) listener_();
}

void AudioDeviceManager::setMtsEsp(MtsEspMaster* master) {  // VP.11
  if (mts_ != nullptr && mts_ != master) mts_->disable();
  mts_ = master;
  const std::string path = hooks_.settingsPath.empty() ? userSettingsPath() : hooks_.settingsPath;
  mtsOn_ = master != nullptr && hooks_.persist && loadMtsEspMaster(path);
  if (master != nullptr && mtsOn_) (void)master->enable(link_->mtsOutput());
  link_->setMtsMaster(master);
}

void AudioDeviceManager::applyFlatten() {  // AF.3 (TB.5: of the project shown; the others get it when they are)
  link_->setEngineLoad([this] { return cpuLoad(flattenCursor_).engine; });
  link_->setAutoSleep({flatten_.on, flatten_.trackPercent, flatten_.projectPercent,
                        static_cast<uint64_t>(static_cast<double>(flatten_.diskGb) * static_cast<double>(1ull << 30))});
}

void AudioDeviceManager::setFlatten(const views::FlattenPrefs& p) {
  flatten_ = p;
  applyFlatten();
  if (!hooks_.persist) return;
  const std::string path = hooks_.settingsPath.empty() ? userSettingsPath() : hooks_.settingsPath;
  if (Status st = saveFlattenPrefs(path, p); !st.ok()) std::fprintf(stderr, "pqdaw: %s\n", st.error().message.c_str());
}

int64_t AudioDeviceManager::flattenBytes() {
  if (!flattenCounted_) link_->countSleepRenders();
  flattenCounted_ = true;
  const std::optional<uint64_t> n = link_->sleepDiskBytes();
  return n ? static_cast<int64_t>(*n) : -1;
}

views::MtsEspState AudioDeviceManager::mtsEsp() {
  if (mts_ == nullptr) return views::AudioPrefsPort::mtsEsp();
  const MtsEspMaster::Status st = mts_->status();
  return views::MtsEspState{st.available, mtsOn_, st.registered, st.canReinitialise, st.clients, st.message};
}

void AudioDeviceManager::setMtsEsp(bool on) {
  if (mts_ == nullptr) return;
  mtsOn_ = on;
  if (on) (void)mts_->enable(link_->mtsOutput());
  else mts_->disable();
  link_->mtsMasterChanged();
  if (hooks_.persist) {
    const std::string path = hooks_.settingsPath.empty() ? userSettingsPath() : hooks_.settingsPath;
    if (Status st = saveMtsEspMaster(path, on); !st.ok()) std::fprintf(stderr, "pqdaw: %s\n", st.error().message.c_str());
  }
  if (listener_) listener_();
}

void AudioDeviceManager::reinitialiseMtsEsp() {
  if (mts_ == nullptr) return;
  mtsOn_ = true;
  (void)mts_->reinitialise(link_->mtsOutput());
  link_->mtsMasterChanged();
  if (listener_) listener_();
}

void AudioDeviceManager::open(const views::AudioSettings& s) {
  opening_ = true;
  // PX.8: the images' block for the device's buffer — the one it ran at for these settings when known (a driver that
  // chose its own, shared WASAPI's period, the null device's 256), else the one asked for.
  const uint32_t block = deviceImageBlock(s.bufferFrames == bufferAsked_ && bufferGot_ != 0 ? bufferGot_ : s.bufferFrames);
  const bool rate = s.sampleRate != engineRate(*link_);
  if (rate || block != link_->config().blockFrames) {
    output_->close();  // the old engine is not called again
    if (Status st = link_->setEngine(s.sampleRate, block); !st.ok()) {
      lastError_ = st.error().message;
      std::fprintf(stderr, "pqdaw: audio: %s\n", lastError_.c_str());
    } else {
      rateChanges_ += rate ? 1u : 0u;
      ++engineRebuilds_;
    }
    output_->rebind(link_->engine());
  }
  requestedInputs_ = wantedInputs();
  OutputConfig c = outputConfigFor(s, cliDeviceIndex_, requestedInputs_);
  c.sampleRate = engineRate(*link_);  // what the engine actually runs at (a failed rebuild kept the old rate)
  settings_.sampleRate = c.sampleRate;
  output_->reconfigure(c);
  applyStreamCopy();
  opening_ = false;
}

void AudioDeviceManager::applyStreamCopy() {
  // Shared WASAPI is heard by those programs already, and an endpoint in exclusive use has no room for a second stream.
  const bool wanted = settings_.driver == AudioDriverType::Asio ||
                      (settings_.driver == AudioDriverType::WasapiExclusive && settings_.streamCopy != settings_.outputDevice);
  output_->streamCopy().configure(wanted ? settings_.streamCopy : std::string(), engineRate(*link_));
}

void AudioDeviceManager::apply(const views::AudioSettings& in) {
  views::AudioSettings s = in;
  s.outputChannels = std::max(s.outputChannels, 1u);
  const OutputStatus st = output_->status();
  const bool noDevice = st.state == OutputStatus::State::Fallback || st.state == OutputStatus::State::Closed;
  if (s == settings_ && !noDevice) return;
  {  // T5.10, DO.1: only the cue pair or the stream copy changed: no reopen
    views::AudioSettings sameCue = s;
    sameCue.cueOutput = settings_.cueOutput;
    sameCue.streamCopy = settings_.streamCopy;
    sameCue.streamCopyName = settings_.streamCopyName;
    if (sameCue == settings_ && !noDevice) {
      settings_ = s;
      output_->setCuePair(s.cueOutput);
      applyStreamCopy();
      save();
      if (listener_) listener_();
      return;
    }
  }
  if (s.driver != settings_.driver || s.outputDevice != settings_.outputDevice) cliDeviceIndex_ = engine::kDefaultDevice;
  lastError_.clear();
  settings_ = s;
  output_->setCuePair(settings_.cueOutput);
  open(settings_);
  save();
}

void AudioDeviceManager::save() {
  if (!hooks_.persist) return;
  const std::string path = hooks_.settingsPath.empty() ? userSettingsPath() : hooks_.settingsPath;
  if (Status st = saveAudioSettings(path, settings_); !st.ok()) {
    lastError_ = st.error().message;
    std::fprintf(stderr, "pqdaw: %s\n", lastError_.c_str());
  }
}

// ---- Device lists -------------------------------------------------------------------------------------------------

const std::vector<engine::DeviceInfo>& AudioDeviceManager::devices(engine::Backend b) {
  auto it = deviceCache_.find(b);
  if (it != deviceCache_.end()) return it->second;
  std::vector<engine::DeviceInfo> list;
  Result<std::vector<engine::DeviceInfo>> r = std::vector<engine::DeviceInfo>{};
  if (hooks_.enumerate) {
    r = hooks_.enumerate(b);
  } else {
    auto dev = hooks_.factory.create ? hooks_.factory.create(b) : engine::createAudioDevice(b);
    if (dev) r = (*dev)->enumerate();
    else r = std::move(dev).error();
  }
  if (r) list = std::move(*r);
  return deviceCache_.emplace(b, std::move(list)).first->second;
}

std::vector<AudioDriverType> AudioDeviceManager::driverTypes() {
  return {AudioDriverType::Asio, AudioDriverType::WasapiShared, AudioDriverType::WasapiExclusive};
}

std::vector<views::AudioDeviceEntry> AudioDeviceManager::outputDevices(AudioDriverType t) {
  std::vector<views::AudioDeviceEntry> out;
  if (t == AudioDriverType::Asio) {
    if (!asioCache_) asioCache_ = hooks_.asioDrivers ? hooks_.asioDrivers() : engine::AsioDriverSource::registry().list();
    const OutputStatus st = output_->status();
    for (const engine::AsioDriverEntry& e : *asioCache_) {
      views::AudioDeviceEntry d{e.name, e.name, 0, 0, false};
      if (st.asioInfo && st.asioInfo->name == e.name) {
        d.inputChannels = st.asioInfo->inputChannels;
        d.outputChannels = st.asioInfo->outputChannels;
      }
      out.push_back(std::move(d));
    }
    return out;
  }
  const auto& list = devices(engine::Backend::Wasapi);
  std::string def;
  for (const engine::DeviceInfo& d : list)
    if (d.isDefaultOutput) def = d.name;
  out.push_back({"", def.empty() ? std::string("System default") : "System default (" + def + ")", 0, 2, true});
  for (const engine::DeviceInfo& d : list)
    if (d.outputChannels > 0) out.push_back({d.endpointId, d.name, 0, d.outputChannels, d.isDefaultOutput});
  return out;
}

std::vector<views::AudioDeviceEntry> AudioDeviceManager::inputDevices(AudioDriverType t) {
  std::vector<views::AudioDeviceEntry> out;
  if (t == AudioDriverType::Asio) return out;  // the driver is the input too
  out.push_back({"", "No input", 0, 0, false});
  for (const engine::DeviceInfo& d : devices(engine::Backend::Wasapi))
    if (d.inputChannels > 0) out.push_back({d.endpointId, d.name, d.inputChannels, 0, d.isDefaultInput});
  return out;
}

views::AudioDeviceCaps AudioDeviceManager::capabilities(const views::AudioSettings& s) {
  views::AudioDeviceCaps c;
  if (s.driver == AudioDriverType::Asio) {
    const OutputStatus st = output_->status();
    const bool open = st.asioInfo && (s.outputDevice.empty() || st.asioInfo->name == s.outputDevice);
    if (open) {
      const engine::DeviceInfo& d = *st.asioInfo;
      c.sampleRates = d.sampleRates;
      c.bufferSizes = asioBufferSizes(d);
      c.maxInputChannels = d.inputChannels;
      c.maxOutputChannels = std::max(d.outputChannels, 1u);
      c.hasControlPanel = true;
    }
    return c;  // a driver that is not open yet: the window offers the common values (one driver per process)
  }
  const engine::DeviceInfo* dev = nullptr;
  for (const engine::DeviceInfo& d : devices(engine::Backend::Wasapi))
    if (d.outputChannels > 0 && (s.outputDevice.empty() ? d.isDefaultOutput : d.endpointId == s.outputDevice)) dev = &d;
  if (!dev) return c;
  c.maxOutputChannels = std::max(dev->outputChannels, 1u);
  if (s.driver == AudioDriverType::WasapiExclusive) {
    c.sampleRates = dev->sampleRates;
    const uint32_t mn = std::max<uint32_t>(dev->minPeriodFrames, 16);
    for (uint32_t b : {mn, 128u, 144u, 192u, 256u, 288u, 384u, 480u, 512u, 960u, 1024u, 2048u})
      if (b >= mn) addUnique(c.bufferSizes, b);
  } else {
    // Shared mode runs at any rate (the Windows audio engine converts to the mix rate, in its own process).
    addUnique(c.sampleRates, dev->preferredSampleRate);
    for (uint32_t r : {44100u, 48000u, 88200u, 96000u}) addUnique(c.sampleRates, r);
    if (dev->sharedMinPeriodFrames > 0) {
      for (uint32_t k = 1; k <= 8; k *= 2)
        if (dev->sharedMinPeriodFrames * k <= std::max(dev->sharedMaxPeriodFrames, dev->sharedMinPeriodFrames))
          addUnique(c.bufferSizes, dev->sharedMinPeriodFrames * k);
    }
    for (uint32_t b : {256u, 480u, 512u, 1024u}) addUnique(c.bufferSizes, b);
  }
  std::sort(c.sampleRates.begin(), c.sampleRates.end());
  std::sort(c.bufferSizes.begin(), c.bufferSizes.end());
  return c;
}

// ---- Status -------------------------------------------------------------------------------------------------------

views::AudioStatus AudioDeviceManager::status() {
  const OutputStatus st = output_->status();
  views::AudioStatus a;
  switch (st.state) {
    case OutputStatus::State::Opening: a.state = views::AudioStatus::State::Opening; break;
    case OutputStatus::State::Running: a.state = views::AudioStatus::State::Running; break;
    case OutputStatus::State::Suspended: a.state = views::AudioStatus::State::Suspended; break;
    case OutputStatus::State::Fallback:
    case OutputStatus::State::Closed: a.state = views::AudioStatus::State::NoDevice; break;
  }
  a.deviceName = st.deviceName;
  a.message = st.message.empty() ? lastError_ : st.message;
  if (const std::string e = output_->streamCopy().error(); !e.empty()) a.message += (a.message.empty() ? "Stream Copy: " : "; Stream Copy: ") + e;  // DO.1
  const engine::StreamInfo& si = st.stream;
  a.sampleRate = si.sampleRate;
  a.bufferFrames = si.bufferFrames;
  a.inputChannels = si.inputChannels;
  a.outputChannels = si.outputChannels;
  if (si.sampleRate > 0) {
    const double msPerFrame = 1000.0 / si.sampleRate;
    double outFrames = si.latencyFrames > 0 ? si.latencyFrames : si.bufferFrames;
    if (si.backend == engine::Backend::Wasapi && output_->running()) {  // measured on the device clock while running
      const auto cs = output_->callbackStats();
      if (cs.meanQueueFrames > 0) outFrames = cs.meanQueueFrames;
    }
    a.outputLatencyMs = (outFrames + st.adapterLatencyFrames) * msPerFrame;
    a.inputLatencyMs = si.inputChannels > 0 ? (si.inputLatencyFrames + st.adapterLatencyFrames) * msPerFrame : 0.0;
  }
  a.revision = st.revision;
  return a;
}

uint64_t AudioDeviceManager::diskUnderruns() { return link_->diskUnderruns(); }  // T5.4
uint64_t AudioDeviceManager::stretchFallbacks() { return link_->stretchFallbacks(); }  // T6.x-fix-warp (M6 review H2)

namespace {

// PX.1: the process's CPU time so far (user + kernel, every thread), in µs. One syscall (UI thread, ≤ 2 Hz per reader).
double processCpuUs() {
  FILETIME created, exited, kernel, user;
  if (!GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user)) return -1.0;
  auto us = [](const FILETIME& f) {
    return static_cast<double>((static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime) * 0.1;  // 100 ns
  };
  return us(kernel) + us(user);
}

double logicalCores() {
  static const double n = [] {  // lint-static-ok: UI thread, computed once
    const DWORD c = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return c > 0 ? static_cast<double>(c) : 1.0;
  }();
  return n;
}

}  // namespace

// PX.1: per reader (the cursor), so the control-bar meter and the Audio panel each get their own interval.
views::CpuLoad AudioDeviceManager::cpuLoad(views::CpuLoadCursor& c) {
  const int64_t now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                          std::chrono::steady_clock::now().time_since_epoch()).count();
  const double dtUs = c.atNs != 0 ? static_cast<double>(now - c.atNs) * 1e-3 : 0.0;
  views::CpuLoad load;
  const double proc = processCpuUs();
  if (dtUs > 0.0 && proc >= 0.0 && c.processUs > 0.0)
    load.process = std::clamp((proc - c.processUs) / (dtUs * logicalCores()) * 100.0, 0.0, 100.0);
  c.processUs = proc;
  c.atNs = now;
  // PX.2: the stream's totals are taken on every read, running or not, so the first read after a resume measures the
  // callbacks since the last read (it used to forget the cursor while suspended and then read 0 for one interval: a
  // key that restarted the stream showed "0 %"). A new device (opens changed) or reset totals (fewer callbacks) began
  // after the last read: all of their time falls in this interval.
  const bool running = output_->running();
  const uint64_t opens = output_->status().opens;
  const auto cs = output_->callbackStats();
  const double busy = cs.meanDurationUs * static_cast<double>(cs.callbacks);
  if (running) {  // else engine < 0: no stream
    const double since = opens == c.opens && cs.callbacks >= c.callbacks ? c.busyUs : 0.0;
    load.engine = dtUs > 0.0 ? std::clamp((busy - since) / dtUs * 100.0, 0.0, 999.0) : 0.0;
  }
  c.opens = opens;
  c.callbacks = cs.callbacks;
  c.busyUs = busy;
  return load;
}

bool AudioDeviceManager::engineAwake() { return link_->modulationLive(); }  // PX.1: awake, or just woken (KB.3)

void AudioDeviceManager::setTestTone(bool on, float levelDb, float hz) { output_->setTestTone(on, levelDb, hz); }

bool AudioDeviceManager::openControlPanel() { return output_->controlPanel().ok(); }

views::AudioThreadInfo AudioDeviceManager::audioThreads() {  // MT.1 (UI thread; the core counts are asked once)
  static const views::AudioThreadInfo info{engine::AudioWorkers::autoThreads(), engine::AudioWorkers::maxThreads()};
  return info;
}

}  // namespace pq::app
