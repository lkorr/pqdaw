#pragma once

// The DAW's audio output (T3.17, T3.18): one device of the chosen backend (our ASIO host, our WASAPI backend shared
// or exclusive), a BlockAdapter at the engine's block, the engine's callback behind a safety clamp to [−1, 1], and
// the preferences' test tone. When no device can be opened (or the device is lost), a NullDevice keeps the engine
// running in real time (compiles are taken, the playhead moves, silently).
//
// One control thread owns the device (COM objects stay on the thread that made them):
//   1. opens and starts it in the background (startup, and every reconfigure()), so the UI never waits for a driver;
//   2. AU.stream: the stream keeps running while the app is in use. Only once the engine has been asleep (engine.h's
//      idle gate) AND the window has been in the background (unfocused or minimised, setForeground) for
//      kBackgroundSuspendSeconds does it stop the stream and prepare the restart (WASAPI's client reset, ~350 ms on
//      some drivers, happens now rather than on play); a stopped stream costs nothing: no device callbacks, and the
//      control thread blocks without a timeout. (Until AU.stream it stopped after 1 s of engine sleep, so every Play
//      after a short pause restarted the driver: the user's click ≈ 100 ms into the sound.) A running stream with
//      the engine asleep costs one memset per buffer and a sleeping engine's early-out;
//   3. any engine wake (transport, param write, audition, publish: Engine::setWakeHook) or the window coming to the
//      foreground restarts a suspended stream at once;
//   3b. AU.stream: every driver start (open, device change, resume, an ASIO driver's reset) is a cold start: the
//      output plays silence and does not run the engine (it stays audioOffline, so a Play pressed meanwhile waits in
//      its queue and starts with the first block the engine runs) until the driver has settled: at least
//      kPrerollSeconds and the stream's output latency + kPrerollCleanBuffers buffers of silence delivered, the last
//      kPrerollCleanBuffers of them with no xrun; bounded by kPrerollMaxSeconds. The output then ramps in over
//      kFadeSeconds. The null device needs none;
//   3c. AU.stream: a stop this side initiates while audio sounds (reconfigure, close, an ASIO driver's reset) fades
//      the output out over kFadeSeconds, then plays silence until the driver's latency has drained, then stops
//      (bounded: a driver that stops calling back is stopped anyway);
//   4. device changes (T3.18): reconfigure() = stop → close → open the new configuration → start (the Program, the
//      engine and its state are untouched: only the device changes); a device that stops on its own while running
//      (WASAPI device removed / invalidated, an ASIO driver whose reset failed) is reopened once, else the output
//      falls back to the NullDevice until the hardware changes (DeviceChangeNotifier: an endpoint added, removed or
//      re-enabled), when the configured device is tried again. No polling for hot-plug: the notifier is an event;
//   4b. TB.2 (project tabs): swapEngine() = another engine under the running stream, no driver restart, no pre-roll. The
//      control thread prepares the next engine (worker pool, latencies, offline) and offers it (swapNext_); the audio
//      thread ramps the output out over kFadeSeconds, takes the engine itself at the top of its next callback (at once
//      when the output is silent anyway: a pre-roll, a mute, a rate mismatch) and ramps in; then the control thread
//      lets go of the old one. A driver that does not call back is stopped, given the engine and started again; an
//      engine of another rate or image block reopens the device. waitSwapped() is what makes destroying the old one safe;
//   5. ASIO driver requests (reset, buffer-size or sample-rate change) are handled by AsioDevice on its own
//      control thread; its stream-changed callback (onStreamChanged) re-prepares the BlockAdapter for a new buffer
//      size, and a new rate that differs from the engine's makes the output play silence (the engine is not run at
//      the wrong rate) and reports `rateMismatch` + the device's rate: the owner (AudioDeviceManager) then rebuilds
//      the engine at that rate (ProjectLink::setSampleRate) and reopens.
//   6. PF.9b: while a real device's stream runs, the process holds a hard working-set minimum (pq/app/resident_memory.h:
//      the working set at the start + headroom, capped; re-sized every second as the project grows or shrinks; released
//      when the stream stops), so machine memory pressure pages other processes before the engine (the device thread
//      of ticket 12-08_20-53-17 stalled on page faults). Not for the NullDevice (nothing to drop out).
// Every stream event (starts, stops, buffers, driver messages, pre-rolls, fades) goes to the process's flight recorder
// (pq/engine/stream_trace.h); the control thread prints its notable events to stdout, the F12 report shows them.
// Nothing here runs on the audio thread except onDevice / onEngine (RT-safe: no allocation, no locks, no syscalls).

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

#include "pq/app/resident_memory.h"
#include "pq/app/stream_copy.h"
#include "pq/core/aligned_buffer.h"
#include "pq/core/result.h"
#include "pq/dsp/tone_preview.h"
#include "pq/engine/audio_device.h"
#include "pq/engine/block_adapter.h"
#include "pq/engine/callback_stats.h"
#include "pq/engine/engine.h"
#include "pq/engine/stream_trace.h"

namespace pq::app {

// What to open. The rate must be the engine's (AudioDeviceManager keeps them equal).
struct OutputConfig {
  engine::Backend backend = engine::Backend::Wasapi;
  engine::ShareMode shareMode = engine::ShareMode::Shared;
  std::string device;                         // WASAPI endpoint id / ASIO driver name; empty: deviceIndex
  uint32_t deviceIndex = engine::kDefaultDevice;  // the backend's numeric id (--device <n>), or its default
  uint32_t sampleRate = 48000;
  uint32_t bufferFrames = 256;
  // The engine's inputs (T6.7: the tracks' inputs, recording; T6.7b: what the tracks use, bounded by the device): ASIO
  // duplex on the driver; WASAPI from the capture endpoint `inputDevice` (empty: no input).
  uint32_t inputChannels = 0;
  std::string inputDevice;  // T6.7b: WASAPI capture endpoint id
  uint32_t outputChannels = 2;  // the master plays on outputs 1/2, the rest get silence
  // MT.1: the engine's audio threads (Preferences "Audio threads"; engine::AudioWorkers::resolveThreads: 0 = Auto,
  // else 1 … logical cores). The pool is made when the stream starts and kept until the device closes.
  uint32_t audioThreads = 0;
  bool operator==(const OutputConfig&) const = default;
};

struct OutputStatus {
  enum class State : uint8_t { Opening, Running, Suspended, Fallback, Closed };
  State state = State::Opening;
  std::string deviceName;
  std::string message;      // why there is no device / what happened last (a reset, a lost device)
  engine::StreamInfo stream;  // the open stream (Fallback: the null device's)
  uint32_t adapterLatencyFrames = 0;  // the BlockAdapter's FIFO (0 in direct mode)
  bool rateMismatch = false;          // the device now runs at stream.sampleRate ≠ the engine's rate (silence)
  uint64_t revision = 0;              // bumps on every change
  uint64_t opens = 0, deviceLosses = 0, streamChanges = 0, suspensions = 0;
  uint64_t hardwareChanges = 0;  // DeviceChangeNotifier events (device lists are stale after one)
  // ASIO: the open driver as AsioDevice::enumerate() reports it (rates, buffer-size rules, channels); the window's
  // choosers come from it. Empty for the other backends (their lists come from enumerate() without a stream).
  std::optional<engine::DeviceInfo> asioInfo;
};

// How long the app must be idle in the background before the output stops its stream (AU.stream).
inline constexpr double kBackgroundSuspendSeconds = 300.0;

// Where devices come from (tests substitute fakes). Called on the control thread.
struct DeviceFactory {
  std::function<Result<std::unique_ptr<engine::AudioDevice>>(engine::Backend)> create;  // null: createAudioDevice
  bool watchHardware = true;  // register a DeviceChangeNotifier (tests drive hardwareChanged() themselves)
  bool allowEnvDisable = true;  // PQ_NO_AUDIO_DEVICE=1 opens the NullDevice (CI, headless runs)
  double backgroundSuspendSeconds = kBackgroundSuspendSeconds;  // tests shorten it
  // PF.9b: hold a hard working-set minimum while a real device's stream runs (tests over scripted devices turn it off,
  // or give a fake `workingSet`; null: the process's own, osWorkingSet()).
  bool keepResident = true;
  WorkingSetApi* workingSet = nullptr;
};

// PX.8: the engine block for a device buffer of `deviceFrames`: engine::engineBlockFor up to the images' block
// `imageFrames`, capped by PQ_ENGINE_BLOCK=<n> when set (measurements: 64 runs the pre-PX.8 block). Any thread.
uint32_t deviceEngineBlock(uint32_t deviceFrames, uint32_t imageFrames = engine::kEngineMaxBlockFrames);
// The images' block for that device (LinkConfig::blockFrames, ProjectLink::setBlockFrames):
// engine::engineImageBlockFor(deviceEngineBlock(deviceFrames)) — 64 or 256. Any thread.
uint32_t deviceImageBlock(uint32_t deviceFrames);

class AudioOutput {
public:
  static constexpr float kMaxToneDb = -12.0f;
  // The cold-start pre-roll (3b above).
  static constexpr double kPrerollSeconds = 0.25;
  static constexpr double kPrerollMaxSeconds = 1.0;
  static constexpr uint32_t kPrerollCleanBuffers = 4;
  // The fade before a stop this side initiates (3c above).
  static constexpr double kFadeSeconds = 0.005;

  // Starts the control thread, which opens `config` in the background. `engine` must outlive the output (or be
  // replaced with rebind()).
  AudioOutput(engine::Engine& engine, OutputConfig config, DeviceFactory factory = {});
  ~AudioOutput();  // stops and closes the device (the engine is no longer called afterwards)
  AudioOutput(const AudioOutput&) = delete;
  AudioOutput& operator=(const AudioOutput&) = delete;

  // Any thread: called (on the control thread, or the notifier's / ASIO's threads) after every status change. Must
  // be thread-safe and quick (the app posts an SDL event to the UI thread). Null removes it.
  void setNotify(void (*fn)(void*), void* user);
  // Asynchronous: stop → close → open `config` → start. config.sampleRate must equal the engine's.
  void reconfigure(const OutputConfig& config);
  // Blocking: stops and closes the device; afterwards the engine is not called until the next reconfigure() (a
  // rate change rebuilds the engine in between).
  void close();
  // TB.2 (4b above): `next` is the engine to drive from now on; the stream keeps running. Any non-audio thread,
  // returns at once; a newer call replaces one that has not begun. `next` is driven by nobody else and stays alive until
  // another swap away from it is over (waitSwapped) or the output is gone. Its transport may be told to play right away.
  void swapEngine(engine::Engine& next);
  // Blocks until no swap waits or runs: from then on only the engine of the last swapEngine() is used and every other
  // one is offline, without this output's wake hook and worker pool: it may be destroyed. At most about the fade and
  // two device buffers, or a driver restart when the driver does not call back. Not on the audio thread.
  void waitSwapped();
  uint64_t swaps() const noexcept { return swaps_.load(std::memory_order_acquire); }  // finished ones
  // After close(): the engine to drive from now on. The old one is not touched again (it may already be destroyed).
  void rebind(engine::Engine& engine);
  // The hardware changed (a device arrived or left): retry the configured device if it is not open. Thread-safe.
  void hardwareChanged();
  // AU.stream: the app window is in the foreground (focused, not minimised). The stream is suspended only after
  // DeviceFactory::backgroundSuspendSeconds in the background with the engine asleep; coming back to the foreground
  // restarts a suspended stream at once (its pre-roll then runs while the user reaches for Play). Any thread.
  void setForeground(bool foreground);
  // T6.4: while on (a MIDI input port is open), the stream is not suspended in the background either: a note played
  // into a backgrounded pqdaw must sound. Any thread.
  void setKeepRunning(bool on);

  OutputStatus status() const;
  OutputConfig config() const;
  // The open device's callback statistics (zeros while closed). Any thread.
  engine::CallbackStats::Snapshot callbackStats() const;
  // PF.9b: the resident working-set minimum (pq/app/resident_memory.h). Any thread.
  ResidentMemory::State resident() const noexcept { return resident_.state(); }
  // The test tone: a sine at hz on outputs 1/2 at levelDb (clamped to ≤ kMaxToneDb). While on, the stream is not
  // suspended. Any thread.
  void setTestTone(bool on, float levelDb, float hz);
  bool testTone() const noexcept { return toneOn_.load(std::memory_order_relaxed); }
  // T4.4: an extra source added into every device block after the engine and the test tone (the circuit editor's
  // patch preview, pq/app/patch_preview.h); while one is set the stream is not suspended. Returns once no device
  // callback uses the previous source any more (so it may be destroyed or rebuilt afterwards). `cb` must stay valid
  // until it is replaced. Any non-audio thread.
  void setExtraSource(const engine::AudioCallback* cb);
  // T5.10: the cue source (the browser's preview): added at the device's buffer, after everything else, into output
  // pair `pair` (0 = outputs 1/2; k = outputs 2k+1/2k+2, falling back to 1/2 when the stream has fewer outputs),
  // clamped there. While one is set the stream is not suspended. Same handshake as setExtraSource. Any non-audio thread.
  void setCueSource(const engine::AudioCallback* cb);
  void setCuePair(uint32_t pair) noexcept { cuePair_.store(pair, std::memory_order_relaxed); }
  // VZ.3: the displays' tone preview (pq/dsp/tone_preview.h), added at the device's buffer into the cue pair after the
  // cue source (never into the engine: no track, recording or render hears it). While it sounds (held or fading) the
  // stream is not suspended. hold / release on the UI thread, then tonePreviewChanged() (wakes a suspended stream).
  dsp::TonePreview& tonePreview() noexcept { return tonePreview_; }
  void tonePreviewChanged();
  // DO.1: the copy of outputs 1/2 for programs that capture Windows audio (configure() on the UI thread).
  StreamCopy& streamCopy() noexcept { return streamCopy_; }
  uint32_t cuePair() const noexcept { return cuePair_.load(std::memory_order_relaxed); }
  // ASIO: the driver's control panel. Errors when no ASIO stream is open.
  Status controlPanel();

  bool ready() const noexcept { return ready_.load(std::memory_order_acquire); }  // the first open finished
  bool running() const noexcept { return running_.load(std::memory_order_acquire); }
  uint64_t suspensions() const noexcept { return suspensions_.load(std::memory_order_relaxed); }
  // AU.stream: a cold-start pre-roll is running (the engine is not run yet); how many have been started.
  bool prerolling() const noexcept { return prerolling_.load(std::memory_order_acquire); }
  uint64_t prerolls() const noexcept { return prerolls_.load(std::memory_order_relaxed); }
  uint64_t fades() const noexcept { return fades_.load(std::memory_order_relaxed); }

private:
  static void onDevice(void* self, const engine::AudioBlock& b) noexcept;  // RT-safe
  void takeEngine(engine::Engine& next) noexcept;                          // RT-safe (TB.2, audio thread)
  bool swapNow(engine::Engine& next);  // TB.2, control thread, lock not held; true: reopen the device for `next`
  uint64_t applyLatency(engine::Engine& eng);  // TB.2: the open stream's latencies; returns status_.streamChanges
  static void onEngine(void* self, const engine::AudioBlock& b) noexcept;  // RT-safe
  static void onWake(void* self);
  static void onHardware(void* self);
  static void onStreamChanged(void* self, const engine::StreamInfo& info);
  static void onBeforeDriverStop(void* self);
  void armPreroll(const engine::StreamInfo& si);  // control threads, the device stopped
  void fadeOut(bool deviceRunning);               // control threads; returns when faded (or at once: nothing sounds)
  void drainTrace(std::unique_lock<std::mutex>& lock);  // control thread: new notable trace events to stdout
  void drainWorkerLogs();  // MT.5 (L5), control thread: the worker pool's RtLogs to stderr
  void controlMain();
  bool openDevice(const OutputConfig& c);  // control thread, lock not held
  void openFallback(const OutputConfig& c, std::string why);
  void closeDevice();                      // control thread, lock not held
  bool startStream(bool notifyUi = true);  // control thread, lock not held
  void stopStream(bool prepareRestart);
  void publish(OutputStatus::State s, std::string message, bool notifyUi = true);
  void notify();
  void addTone(const engine::AudioBlock& b) noexcept;  // RT-safe
  float toneHzNow() const;

  // Stored by the audio thread (takeEngine, only while the control thread waits for it) or by the control thread with no
  // callback running, under engineMutex_.
  std::atomic<engine::Engine*> engine_;
  // TB.2: held by whoever else follows engine_ (an ASIO driver's reset, on its control thread); the swap takes it before
  // it lets go of the old engine. Taken before mutex_, never while waiting for the device.
  std::mutex engineMutex_;
  DeviceFactory factory_;
  StreamCopy streamCopy_{factory_.create};  // DO.1
  ResidentMemory resident_;  // PF.9b: control thread (state() any)
  // Device (control thread; adapter_ also from AsioDevice's control thread in onStreamChanged, while the driver's
  // audio thread is stopped).
  std::unique_ptr<engine::AudioDevice> device_;
  std::unique_ptr<engine::AudioWorkers> workers_;  // MT.1: the engine's audio worker pool (control thread)
  engine::BlockAdapter adapter_;
  uint32_t engineOuts_ = 2;  // channels the adapter / engine produce (≤ 2); the device's others are zeroed
  uint32_t engineIns_ = 0;   // T6.7: the device's input channels handed to the engine (≤ kMaxChannels)
  // T6.7b: the record latency's output part and the adapter FIFO (control thread, before start); the last measured round
  // trip the recorder got (audio thread); why the stream's inputs did not open (mutex_).
  uint32_t recOut_ = 0, recAdapter_ = 0;
  int64_t lastRoundTrip_ = -1;
  std::string inputNote_;
  AlignedBuffer<float> zeroIn_{16384};  // T6.7: an input the device did not deliver this block reads silence
  // T6.6: a device with 4 or more outputs also runs the engine's click pair (Engine::setClickPair): two more adapter
  // channels into clickBuf_ (clickCap_ frames each), added into the cue pair while the metronome plays on it.
  uint32_t clickOuts_ = 0;
  uint32_t clickCap_ = 0;
  AlignedBuffer<float> clickBuf_;
  // T6.6: prepares adapter_ for a device with `deviceOuts` outputs and `deviceFrames` frames (engineOuts_, the click
  // pair). Control thread (or AsioDevice's, the driver stopped).
  bool prepareAdapter(uint32_t deviceIns, uint32_t deviceOuts, uint32_t blockFrames, uint32_t deviceFrames);
  bool fallback_ = false;
  std::atomic<bool> silence_{false};  // rate mismatch: the engine is not run
  std::atomic<bool> streamRunning_{false};

  std::thread control_;
  mutable std::mutex mutex_;
  std::condition_variable cv_;
  bool quit_ = false, wakeRequest_ = false, hwChanged_ = false, closeRequest_ = false, parked_ = false;
  bool panelRequest_ = false;
  engine::Engine* swapTo_ = nullptr;  // TB.2: the swap that waits (mutex_)
  bool swapping_ = false;             // TB.2: one runs (mutex_)
  bool foreground_ = true;
  float toneHz_ = 440.0f;
  std::optional<OutputConfig> pending_;
  OutputConfig config_;
  OutputStatus status_;
  void (*notifyFn_)(void*) = nullptr;
  void* notifyUser_ = nullptr;
  std::atomic<bool> ready_{false}, running_{false};
  std::atomic<uint64_t> suspensions_{0};

  // AU.stream: the cold-start pre-roll. Armed off the audio thread before a start (prerollArmed_ released after the
  // targets), run by onDevice.
  struct Preroll {
    bool active = false;
    uint32_t buffers = 0, clean = 0;
    uint64_t frames = 0, xruns = 0, t0 = 0;
  };
  std::atomic<bool> prerollArmed_{false}, prerolling_{false};
  uint64_t prerollTarget_ = 0, prerollMax_ = 0;  // frames; written before prerollArmed_ is released
  double ticksPerUs_ = 1.0;
  Preroll pre_;  // audio thread
  std::atomic<const engine::CallbackStats*> devStats_{nullptr};
  std::atomic<uint64_t> prerolls_{0}, fades_{0};
  // AU.stream: the fade before a stop. fadeOut() sets the lengths, then requests; onDevice ramps, mutes, counts the
  // drained silence, and reports drained.
  static constexpr uint32_t kFadeNone = 0, kFadeArming = 1, kFadeRequested = 2, kFadeMuted = 3, kFadeDrained = 4;
  std::atomic<uint32_t> fade_{kFadeNone};
  uint32_t fadeLen_ = 1, fadePos_ = 0;  // fadePos_: audio thread
  uint64_t fadeDrain_ = 0, fadeSilent_ = 0;  // fadeSilent_: audio thread
  uint32_t fadeInLen_ = 1;   // the ramp in after a pre-roll (written with the pre-roll's targets)
  uint32_t fadeInLeft_ = 0;  // audio thread
  // TB.2: the swap's handover. The control thread offers swapNext_; the audio thread clears it when it takes the engine
  // (the control thread when it gives up waiting: whoever's exchange succeeds), then sets swapTaken_.
  std::atomic<engine::Engine*> swapNext_{nullptr};
  std::atomic<bool> swapTaken_{false};
  uint32_t swapPos_ = 0;  // audio thread: frames of the ramp out done (of fadeInLen_)
  std::atomic<uint64_t> swaps_{0};
  // The trace drain (control thread).
  uint64_t traceCursor_ = 0, traceT0_ = 0;
  engine::TraceFormat traceFmt_;

  // Test tone: written by any thread, read by the audio thread (relaxed: a tone change may take one block).
  std::atomic<bool> toneOn_{false};
  std::atomic<const engine::AudioCallback*> extra_{nullptr};
  std::atomic<bool> keepRunning_{false};  // T6.4
  std::atomic<uint32_t> inExtra_{0};  // the audio thread is inside the extra source (setExtraSource's handshake)
  std::atomic<const engine::AudioCallback*> cue_{nullptr};  // T5.10
  std::atomic<uint32_t> inCue_{0};
  std::atomic<uint32_t> cuePair_{0};
  std::atomic<float> toneGain_{0.0f};
  std::atomic<uint32_t> toneInc_{0};
  uint32_t tonePhase_ = 0;  // audio thread
  dsp::TonePreview tonePreview_;  // VZ.3 (its tables are built with the output, off the audio thread)
  uint32_t tonePair_ = UINT32_MAX;  // audio thread: the first channel the tone was last added into (a move crossfades)
};

// The sine table the tone reads (2048 points + 1 guard, built once). Exposed for the RT test.
const float* toneSineTable() noexcept;

}  // namespace pq::app
