#pragma once

// The playback link's plugin instances (VP.4, docs/plans/VP.md D3 "Instances live outside images"; ARCHITECTURE
// "Plugin hosting"). One HostedPlugin (pq/plugins/hosted_plugin.h) per plugin device of the document, keyed by its
// DeviceId, created and activated on the main thread by sync() (a structural change), never by a compile: instances
// survive recompiles, topology swaps and hot swaps; the lowering only names their slots (LowerOptions::pluginSlotOf).
//
//   slots      a fixed table of kMaxPluginSlots engine::PluginSlot pointers (Resources::plugins): a device keeps its
//              index while it exists. A removed device's instance is shut down at once (its slot passes through), its
//              state kept for an undo (stateCache); its index is reused only kSlotReuseSeconds later. SW.1 (review
//              SW-B-01): the slot object lives while anything can still call it: every image whose ops name the index
//              holds the index's hold token (holdOf → UnitImage::keepAlive, released off the audio thread by the
//              program's reclaimer), and so does the table itself until the index is reused (an image built from it
//              gets the same slot). The retired instance waits in the graveyard and is freed on the main thread (sync /
//              pump) once its token has no holder — not on a clock: a failed compile or a stopped device can keep an
//              old image alive for any time.
//   missing    a plugin that is not installed (or fails to load) gets a missing slot: a pass-through effect, a silent
//              instrument; the device keeps its description and state (the status line names it: missing()).
//   state      created from the stateCache (undo of a delete; VP.4b: an offline render's seedStates, the live instances'
//              states when it started), else `<projectDir>/plugins/<PluginRef::state>.bin` (else the fallback folder's:
//              a recovered autosave's); a save writes every live instance's state there (content-addressed:
//              FNV-1a 64; captureStates + writePluginStates); captureStates() takes them in memory (a save, an
//              autosave, an export's start).
//              VP.13a (review H1): the cache is keyed by (device, plugin identity "<format>:<uid>"): a hot-swap keeps the
//              device id, so its new plugin is made from ITS cached state or none, and an undo / redo of A <-> B gives
//              each its own; a blob names its plugin (plugins::stateIdentity) and loadState refuses another's.
//   params     on creation the document's exposed values are set (setParam: the controller now, the processor at the
//              first block), so a latency param is reported before the first lowering reads it.
//   pump()     the main thread's turn (the app loop's kPluginPump event, a 50 ms poll while plugins exist): every
//              instance's requests — restart (deactivate → activate, the buses read again; at most one per pump),
//              latency changed (VST3: a restart when the reported latency differs; relower: a new PDC plan), param edits
//              from its editor (returned for the link to dispatch as SetDeviceParam, one undo step per gesture), params
//              changed in the plugin (returned: the link re-reads the exposed values into the document, no undo step),
//              a CLAP param-info rescan (its table rebuilt, slot suspended), request_process / request_flush (wake:
//              the next block calls it), output values and the values the processor was given → the VST3 edit
//              controller (VP.13a, review M1 / M3 / M4 / M5 / L5). Offline pools: pumpOffline, between render chunks.
//
//   deferred   BR.S / PB.8 (Config::deferCreate, the app's live pool; audit finding 3): a plugin device ADDED BY A
//              COMMAND or that came WITH A LOADED PROJECT (sync's mayDefer: a dispatch, a Reset, the link's first
//              document) is not created inside that call. It gets its slot at once with a placeholder (the
//              missing-plugin slot: an effect passes through, an instrument is silent) and is `pending`: the views
//              paint its block ("Loading <name>…") and say so (placeholderShown), and a later pump() creates it, the
//              placeholder retired as a hot-swapped instance is, PumpResult::relower for the compile that names the
//              real slot. Without a painted placeholder (no view shows it) it is due at the second pump at least
//              kDeferSeconds after the add; painted ones go first.
//              PB.8, turns: every plugin call stays on the main thread (docs/QUESTIONS "PB.8-a": VST3 / CLAP main-thread
//              rules, and an editor's window lives on the thread with the message loop), so the main thread is busy for
//              ONE plugin's load at a time: after a deferred create the next one waits until the app presented a frame
//              (framePresented) or Config::turnSeconds passed (no frame: minimised, headless) — the loop drains its
//              input and paints between two loads. What needs no plugin code is done before, on the pool's prefetch
//              thread: the state blob read and the plugin's binary read through once (the OS file cache: the load's
//              disk time); a pending device is due only when its prefetch is done. A removed pending device, a Reset
//              and the pool's end drop the queue (the thread is joined at the end; it holds no document or instance).
//              States (captureStates: a save, an autosave, an export's / freeze's / bounce's start) never
//              force a load: a pending device's state is the blob it will be created from (the cache, the prefetch,
//              the project's file), so an offline render — whose own pool creates every instance at once — plays it
//              with the same state while the live one still loads.
//              An undo and an offline pool create at once, as before. Every create (deferred or not) runs under
//              PluginInstance::LoadWatch: a load that hangs the UI thread can be quit (the plugin watchdog names it); a
//              load that fails leaves the missing-plugin slot (missing()).
//              BIGSET-1, the order: a device whose editor was asked for, then the tracks that are heard, then the others
//              (muted, silenced by a solo, on a deactivated track or inside such a group: whyUnheard); within each the
//              painted ones, then by id. The prefetch goes in the same order and reads a binary once, however many
//              devices play it.
//              Config::announce (the app): a create is named first (PumpResult::loading, the status line) and waits for a
//              frame presented after that, so the window says what it waits for while the plugin holds the main thread.
//              Without frames (setNoFrames: minimised) it does not wait.
//              SS.8, the hand: what a load takes is the plugin's own start-up (up to 5 s in one piece, on the main thread by the
//              formats' rules: it cannot be cut). So while the user's hand is in the window (setHandBusy: a key, the pointer or the
//              wheel a moment ago, a button down) the next of several waits for a pause, Config::handSeconds at most. Not
//              waiting: a plugin that loads alone (just added), one whose editor was asked for, one that took less than
//              Config::shortLoad the last time.
//
//   asleep     BIGSET-1: a plugin that is SWITCHED OFF (its device or a group around it: pluginSwitchedOff) is not in the
//              graph and is not created: the placeholder holds its slot, it is neither pending nor missing. It is
//              created when it is switched on (a deferred device then, in an undo too) or needed (need(): its editor is
//              opened). One that has its instance keeps it when it is switched off; one still pending goes back to sleep.
//              Its STATE is the blob it will be made from: every place that wants a state (a save, an autosave, a copy, a
//              preset, an export, a freeze key, the removal an undo brings back) gets it through heldState, which keeps it
//              in stateCache_ from then on, so a later save's prune or a recovered autosave's end cannot take the only
//              copy. The document's param values win over it when it is made, as for any device.
//
//   shadows    BR22.Q (doc::resampleShadows): while an audio track on Resampling is armed or monitors In, the tracks on
//              its way to the master run a second time without it, and every plugin on them gets a second instance for
//              that (shadowSlotOf; keyed by device AND recording track). It is made from the original's state as it is
//              now and the document's values, by the same turns as a deferred device (createShadows: at once, for a
//              take that starts), and retired when the track is disarmed; the original is never touched. It follows the
//              original: the exposed params through the graph (both patches read the same ones), an edit in the
//              original's editor param by param, anything else that moves its state (a preset) as a whole state
//              kFollowSeconds after the last sign of it, when the two differ (followState: at once). It has no editor, is
//              in no save, and nothing it reports reaches the document.
//
// Threads: everything on the main thread except slotOf / latencyOf / slots (any thread: the compile worker). VP.4b: a
// pool with Config::mainThread (an offline render's, on a worker) runs sync / reset / restart and its destruction —
// every plugin create, activate, state and destroy call — through it, on the main thread; only process() runs on the
// render's threads.

#include <atomic>
#include <functional>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "pq/app/main_thread_calls.h"
#include "pq/core/result.h"
#include "pq/document/model.h"
#include "pq/engine/mts_tables.h"
#include "pq/engine/plugin_slot.h"
#include "pq/plugins/descriptor.h"
#include "pq/plugins/host_requests.h"

namespace pq::plugins {
class HostedPlugin;
}

namespace pq::app {

inline constexpr uint32_t kMaxPluginSlots = 1024;
inline constexpr double kSlotReuseSeconds = 10.0;

// PluginRef (the document's) ↔ PluginDescriptor (the scanner's).
doc::PluginRef pluginRefOf(const plugins::PluginDescriptor& d);
plugins::PluginDescriptor descriptorOf(const doc::PluginRef& r);
// FNV-1a 64 as 16 lower-case hex digits (PluginRef::state).
std::string stateKey(std::span<const uint8_t> blob);

// VP.4b: plugin states in memory, by device (PluginPool::captureStates).
using PluginStates = std::vector<std::pair<doc::DeviceId, std::vector<uint8_t>>>;
// Any thread (file I/O): each state written to `<dir>/plugins/<key>.bin` (durably, pq/core/file_io.h; an existing file
// of its size is kept: content-addressed); the keys by device.
Result<std::vector<std::pair<doc::DeviceId, std::string>>> writePluginStates(const std::string& dir,
                                                                             const PluginStates& states);
// Any thread (file I/O), AU.2: after `saved` was written to `dir`, every `<dir>/plugins/*.bin` it does not name is
// deleted (a project folder would otherwise grow by a blob per changed state per save). Never before the project file:
// a crash in between would leave the previous file naming deleted states.
void prunePluginStates(const std::string& dir, const doc::Project& saved);

// BIGSET-1: whether plugin device `d` of track `t` is switched off: itself or a group around it (the lowering leaves it
// out). A deactivated TRACK is not that: its plugins are created, after those that are heard.
bool pluginSwitchedOff(const doc::Track& t, const doc::Device& d) noexcept;

class PluginPool {
public:
  struct Config {
    double sampleRate = 48000.0;
    uint32_t maxBlockFrames = 512;
    bool offline = false;  // an offline render's pool (VST3 kOffline, CLAP render offline)
    MainThreadCalls* mainThread = nullptr;  // VP.4b: the plugins' lifecycle calls go through it (header comment)
    double (*clock)() = nullptr;            // SW.1: seconds for the slot-reuse delay (tests; null: steady_clock)
    bool deferCreate = false;               // BR.S / PB.8: added and loaded devices are created at later pumps (header comment)
    double turnSeconds = 0.05;              // PB.8: without a presented frame, the wait between two deferred creates
    bool announce = false;                  // BIGSET-1: a deferred create is named and shown first (header comment)
    double handSeconds = 3.0;               // SS.8: how long a busy hand holds one create back (header comment)
    double shortLoad = 0.03;                // SS.8: nobody feels one that takes less: it does not wait for the hand
  };
  // BIGSET-1: with `announce`, a frame that does not come is given up after this long AND this many pumps (the loop draws
  // between two pumps: it had its chance even when something else held the main thread meanwhile).
  static constexpr double kFrameSeconds = 2.0;
  static constexpr uint32_t kFramePumps = 8;
  static constexpr double kDeferSeconds = 0.02;  // BR.S: an unpainted pending device waits at least this long
  static constexpr double kFollowSeconds = 0.25;  // BR22.Q: a shadow takes a moved state once it has been still this long
  explicit PluginPool(const Config& c);
  ~PluginPool();
  PluginPool(const PluginPool&) = delete;
  PluginPool& operator=(const PluginPool&) = delete;

  // Main thread. The wake-up every instance's requests call (HostRequests::setWaker), set before sync().
  void setWaker(plugins::HostRequests::Waker w, void* user);  // (the live instances' too)
  // VP.6: called on the main thread right before an instance is shut down (its device removed, a Reset, the pool
  // destroyed): the editor host closes the device's editor and destroys its windows while the instance still lives.
  void setBeforeShutdown(std::function<void(doc::DeviceId)> f) { beforeShutdown_ = std::move(f); }
  // Main thread: where saved states are read from (the project's folder; "" none).
  void setProjectDir(std::string dir) { projectDir_ = std::move(dir); }
  // Main thread (VP.4b): where a state the project folder lacks is looked for (a recovered autosave's folder; "" none).
  void setFallbackDir(std::string dir) { fallbackDir_ = std::move(dir); }
  // Before the first sync (VP.4b): the states instances are created with (an offline render: the live ones).
  void seedStates(const PluginStates& states);
  // Main thread: instances for the plugin devices of `p`, removed ones shut down. True: a slot or a latency the
  // lowering reads changed. `mayDefer` (BR.S / PB.8): new devices may be created later (Config::deferCreate; a
  // command's add, a loaded project).
  bool sync(const doc::Project& p, bool mayDefer = false);
  // BR.S: whether the device waits for its instance (a placeholder holds its slot), and the views' word that its
  // placeholder block was painted (its create is due at the next pump: the waker is called).
  bool pending(doc::DeviceId d) const;
  void placeholderShown(doc::DeviceId d);
  size_t pendingCount() const noexcept { return pendingCount_; }
  std::vector<doc::DeviceId> pendingDevices() const;  // VS.54: which; no shadows (nobody hears them)
  // BIGSET-1, main thread: whether the device is switched off and has no instance (the header's "asleep").
  bool asleep(doc::DeviceId d) const;
  // BIGSET-1, main thread: something needs the instance of a device that is asleep (its editor): it is on its way now,
  // before the others. Nothing for any other device.
  void need(doc::DeviceId d, const doc::Project& p);
  // BIGSET-1, main thread: no frame can be presented now (minimised, no window): announced creates do not wait for one.
  void setNoFrames(bool none) noexcept { noFrames_ = none; }
  // SS.8, main thread: whether the user's hand is in the window now (the header's "the hand"); looked at by the next pump.
  void setHandBusy(bool busy) noexcept { handBusy_ = busy; }
  // BIGSET-1, main thread: whether pump() has anything to do again and again (an instance, a pending or a retired one).
  bool needsPump() const noexcept;
  uint64_t binariesRead() const;  // BIGSET-1 (tests): plugin files the prefetch read through
  // PB.8, main thread: the app presented a frame (the next deferred create's turn: the header comment).
  void framePresented();
  // Main thread (VP.11): the MTS-ESP output the MtsEsp pitch out reads and each plugin device's table / MIDI channel
  // (by device id; absent: 0, the default table), applied to the live instances now and to every later one.
  void setMts(const engine::MtsOutput* out, std::map<uint32_t, uint8_t> channels);
  // Main thread: every instance shut down, the state cache dropped (New / Open: device ids restart).
  void reset();
  // Main thread: a new rate / block size (a device restart): every instance deactivated and activated again.
  Status restart(double sampleRate, uint32_t maxBlockFrames);

  // Any thread.
  uint32_t slotOf(doc::DeviceId d) const;     // doc::kNoPluginSlot: none
  uint32_t latencyOf(doc::DeviceId d) const;  // the live instance's (0 for a missing one)
  // BR22.Q (the header's "shadows"): the second instance of `d` in the shadow of recording track `by`.
  uint32_t shadowSlotOf(doc::DeviceId d, doc::TrackId by) const;
  uint32_t shadowLatencyOf(doc::DeviceId d, doc::TrackId by) const;
  // VP.13a (review L3): atomics — written on the main thread (sync), read by the compile worker (image builds).
  std::span<const std::atomic<engine::PluginSlot*>> slots() const noexcept { return {slots_.get(), kMaxPluginSlots}; }
  // Any thread (the compile worker's bind, SW.1): what keeps slot `index`'s object alive for an image that names it
  // (UnitImage::keepAlive); null: no slot there.
  std::shared_ptr<const void> holdOf(uint32_t index) const;

  struct Edit {
    doc::DeviceId device;
    uint32_t param = 0;
    double value = 0.0;
    plugins::ParamEdit::Kind kind = plugins::ParamEdit::Kind::Value;
  };
  struct PumpResult {
    bool relower = false;      // a latency changed: the link compiles again (a new PDC plan)
    bool arrived = false;      // BIGSET-1: a deferred device got its instance: a compile too, but it may wait for more
    std::string loading;       // BIGSET-1: not empty: created next, after a frame that says so ("Loading Wider (4 of 37)")
    bool wake = false;         // BR22.M: an editor is open or a plugin asked to be processed: the engine must not sleep
    std::vector<Edit> edits;   // editor edits in order (Begin … Value … End per gesture; Output values)
    std::vector<doc::DeviceId> paramsChanged;  // VP.13a (review M4): their values changed in the plugin
    std::vector<doc::DeviceId> stateMoved;     // AF.0: their own state may have changed (each once): frozen renders re-plan
    doc::DeviceId made;       // VS.54: the pending device that has its instance now (or the missing one); invalid: none
    bool stateDirty = false;  // AU.2: a plugin's own state changed (VST3 setDirty, CLAP mark_dirty): the project is dirty
  };
  // Main thread (the header comment). `current` (BR.S): the current document, for the pending devices' creation (null:
  // none is created by this pump).
  PumpResult pump(const doc::Project* current = nullptr);
  // Any thread (VP.13a, review M13): an offline render's pool pumped through Config::mainThread (between chunks): its
  // instances' restarts, CLAP callbacks and timers run as a live pool's do; edits are dropped (no editor, no document).
  void pumpOffline();

  // Main thread (VP.4b): every live instance's state as it is now (autosave, an export's start); none for those that
  // save nothing. PB.8: a pending device's is the blob it will be created from (no load is forced); BIGSET-1: so is the
  // one of a device that is asleep, and of a missing plugin.
  // `only` (AF.0): just these devices'.
  PluginStates captureStates(const std::vector<doc::DeviceId>* only = nullptr);

  // BR22.Q, main thread: the shadows still waiting for their instance get it now (a take starts). True: one was made
  // (the link compiles again: a slot of its own).
  bool createShadows(const doc::Project& p);
  // BR22.Q, main thread: the state of `d` was loaded by the host: its shadows take it now.
  void followState(doc::DeviceId d);

  // BIGSET-1: SETTINGS A PLUGIN REFUSES. A plugin whose loadState refuses its saved state plays with its defaults, and those
  // must not be saved over the user's settings: the refused blob is KEPT. Until the user changes the plugin it is, byte for
  // byte, what captureStates and retire give (so what a save, an autosave, a copy, a preset and an undo carry). From then on
  // the instance's state is, with the kept blob behind it in the same blob (plugin_pool.cpp withKept; stripped before a
  // plugin sees it): what counts as the user's change can be a plugin's own doing, so nothing is ever dropped.
  // A change by the user: a document edit of one of its params (userEdited); a state the host loads into it (loadState: a
  // preset); while or after its editor was open, a gesture, a dirty or params-changed notice from the pump after the one
  // that first saw it open on, or a state that differs from that first one. What a plugin raises before that is its own.
  bool keepsRefused() const noexcept;  // any device whose refused blob still stands for its state
  void userEdited(doc::DeviceId d);
  // A state the host loads into the live instance (a preset; a copy's, just after it was added). Errors: the plugin's.
  Status loadState(doc::DeviceId d, std::vector<uint8_t> blob);
  std::vector<std::string> takeRefused();   // the plugins (one name per device) that refused since the last call, once each
  std::string describeRefused() const;      // report lines ("" none): name, device, why, which state is saved

  // BR22.Q, main thread: the tracks a running take records from Resampling (LowerOptions::takes), for the next sync.
  void setTakes(std::vector<doc::TrackId> takes) { takes_ = std::move(takes); }
  // BR22.Q, main thread: the names of the plugins that play but whose shadow did not load (one instance only, a licence).
  std::vector<std::string> failedShadows() const;

  // Main thread (tests, the status line).
  plugins::HostedPlugin* find(doc::DeviceId d);
  plugins::HostedPlugin* findShadow(doc::DeviceId d, doc::TrackId by);  // BR22.Q
  std::vector<doc::DeviceId> missing() const;
  size_t size() const noexcept { return live_.size(); }
  size_t buried() const noexcept { return graveyard_.size(); }  // SW.1: retired instances an image may still call

private:
  struct Entry {
    uint32_t slot = 0;
    std::string key;  // the PluginRef's identity (format:uid) it was made for
    std::string state;  // PB.8: the PluginRef's saved-state key when it was added (a pending device's blob)
    std::unique_ptr<plugins::HostedPlugin> plugin;
    // BR.S: its instance is still to create (plugin: the placeholder); when it was added, the pumps since, painted
    bool pending = false, painted = false;
    bool asleep = false;  // BIGSET-1: switched off, no instance (plugin: the placeholder); never with `pending`
    bool asked = false;   // BIGSET-1: need(): created although it is switched off, and first
    double since = 0.0;
    uint32_t pumps = 0;
    // BR22.Q: the device it plays; `by`: the recording track it is a shadow for (invalid: the device's own instance)
    doc::DeviceId device;
    doc::TrackId by;
    double movedAt = -1.0;  // a shadow: when its original's state last moved (< 0: it has it)
    // BIGSET-1 ("settings a plugin refuses"): the refused blob (empty: none), why, whether it still is the device's state;
    // the instance's state when its editor was first seen open; no pump since the instance was made
    std::vector<uint8_t> kept;
    std::string keptWhy;
    bool keptCounts = false;
    std::optional<std::vector<uint8_t>> atOpen;
    bool fresh = true;
    bool shadow() const noexcept { return by.valid(); }
  };
  // BR22.Q: live_ keys of shadows, from here up (no document id is that large: lower.h nodeIdFor), per (device,
  // recording track). Under mu_.
  static constexpr uint32_t kShadowKeys = 0x80000000u;
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> shadowKeys_;
  uint32_t shadowKey(doc::DeviceId d, doc::TrackId by);  // main thread (allocates)
  std::pair<uint32_t, uint32_t> shadowLookup(doc::DeviceId d, doc::TrackId by) const;
  void createEntry(uint32_t id, const doc::Device& d, Entry& e);  // a pending entry's instance, its placeholder buried
  void takeState(Entry& shadow);                                  // the original's state, when it differs
  std::vector<uint8_t> stateNow(doc::DeviceId d);                 // captureStates of one device (empty: none)
  void create(const doc::Device& d, Entry& e);  // BR.S: the slot taken, the instance made, the table set
  void createPending(const doc::Project& p, PumpResult& r);   // ... of the one due pending device whose turn it is
  // BIGSET-1: the due pending device that goes next (0: none now).
  uint32_t nextPending(const doc::Project& p);
  bool handHolds(const Entry& e);  // SS.8: its create waits for a pause of the user's hand
  void setPending(uint32_t id, const doc::Device& d, Entry& e);  // BIGSET-1: it waits for its instance from now on
  void wakeEntry(uint32_t id, const doc::Device& d, Entry& e);   // BIGSET-1: an asleep one is to be created
  // PB.8: the blob a device is created from (the cache, the prefetch, the project's / fallback folder's file; empty:
  // none), moved out of the cache; a missing file is reported.
  std::vector<uint8_t> stateFor(uint32_t device, const std::string& who, const std::string& state, const std::string& name);
  // BIGSET-1: the same for a device without an instance that gives its own: a copy, the blob stays in the cache.
  std::vector<uint8_t> heldState(uint32_t device, const Entry& e);
  void prefetch(uint32_t id, const doc::Device& d);           // PB.8: queued on the prefetch thread
  void retire(uint32_t device, Entry& e);
  void stopAll(const std::function<bool(uint32_t, const Entry&)>& which);  // VP.13a (review L1): their requestStop
  void buryOld();  // SW.1: frees the graveyard's instances nothing holds any more (main thread)
  double now() const;
  std::unique_ptr<plugins::HostedPlugin> make(const doc::Device& d, Entry& e);
  // BIGSET-1: the state of a device with an instance as it is to be stored (empty: it gives none).
  std::vector<uint8_t> ownState(Entry& e);
  void refused(Entry& e, std::vector<uint8_t> blob, const std::string& why, const std::string& name);
  uint32_t takeSlot();
  template <class F>
  void onMain(F&& f) {  // the lifecycle calls (Config::mainThread)
    if (cfg_.mainThread != nullptr) cfg_.mainThread->call(std::function<void()>(std::forward<F>(f)));
    else f();
  }
  bool syncHere(const doc::Project& p, bool mayDefer);
  void resetHere();
  size_t pendingCount_ = 0;  // BR.S
  size_t batchDone_ = 0;     // BIGSET-1: created since pendingCount_ was last 0 ("n of m")
  // BIGSET-1: the device named last and not created yet (0: none), when, and the pumps since.
  uint32_t announced_ = 0;
  double announcedAt_ = 0.0;
  uint32_t announcedPumps_ = 0;
  bool noFrames_ = false;
  std::vector<std::string> refused_;  // BIGSET-1: takeRefused
  std::set<uint32_t> refusedTold_;    // ... the devices it named in this project
  // PB.8: when the last deferred create ended (0: none yet) and whether a frame was presented since (BIGSET-1: or since
  // the next one was named).
  double lastCreate_ = 0.0;
  bool framed_ = true;
  // SS.8: the hand; since when it holds the next create back (< 0: it does not); what each plugin's last create took (seconds).
  bool handBusy_ = false;
  double heldSince_ = -1.0;
  std::map<std::string, double> took_;
  struct Prefetch;  // PB.8 (plugin_pool.cpp): the thread, its queue and results
  std::unique_ptr<Prefetch> prefetch_;

  Config cfg_;
  std::string projectDir_, fallbackDir_;
  plugins::HostRequests::Waker waker_ = nullptr;
  void* wakerUser_ = nullptr;
  // kMaxPluginSlots (fixed: Resources::plugins points into it).
  std::unique_ptr<std::atomic<engine::PluginSlot*>[]> slots_;
  std::map<uint32_t, Entry> live_;                              // by device id
  // Shut down; each kept until its slot's hold token has no holder (SW.1; header comment).
  struct Buried {
    std::unique_ptr<plugins::HostedPlugin> plugin;
    std::weak_ptr<const void> hold;
  };
  std::vector<Buried> graveyard_;
  std::vector<std::pair<uint32_t, double>> freed_;                 // slot index, time it was freed
  uint32_t nextSlot_ = 0;
  // (device id, "<format>:<uid>") → a removed instance's state (undo; VP.13a, review H1: never another plugin's).
  std::map<std::pair<uint32_t, std::string>, std::vector<uint8_t>> stateCache_;
  std::set<std::pair<uint32_t, std::string>> missingTold_;  // stateFor: (device, state) whose file is missing and was reported
  mutable std::mutex mu_;                                // slotOf / latencyOf / holdOf vs sync
  // SW.1: per slot index, the token images hold (UnitImage::keepAlive); replaced when the index is reused. Under mu_.
  std::unique_ptr<std::shared_ptr<const void>[]> holds_;
  std::map<uint32_t, std::pair<uint32_t, uint32_t>> lookup_;  // device → (slot, latency), what the lowering reads
  std::map<uint32_t, uint32_t> gesture_;                       // device → open editor gestures
  std::function<void(doc::DeviceId)> beforeShutdown_;          // VP.6
  const engine::MtsOutput* mtsOut_ = nullptr;                  // VP.11
  std::map<uint32_t, uint8_t> mtsChannels_;
  std::vector<doc::TrackId> takes_;  // BR22.Q (setTakes)
};

}  // namespace pq::app
