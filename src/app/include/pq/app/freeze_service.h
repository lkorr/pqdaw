#pragma once

// Frozen-track renders (FZ.2; docs/plans/RB.md D2, D3, "### FZ.2"; pq/document/lower.h "Frozen tracks").
//
// A frozen track plays an app-owned render of its OWN contribution — what its blocks and its own cables give its mixer
// input; the mixer (volume, pan, sends, mute, routing) stays live — through one clip player instead of its circuit. The
// playback link owns a FreezeService (LinkConfig::freeze) and publishes each finished render as a one-clip audio sequence
// in a clip slot of its own; LowerOptions::frozenSlotOf names that slot only while the render in it is current, so the
// track plays live meanwhile (render missing, stale, or failed).
//
//   planFreeze      the render document of frozen track F and its key. The document is the project pruned to F and the
//                   tracks whose blocks feed F's blocks through cables (transitively; a cable from another track's notes
//                   included), with their ancestors (tuning inheritance) as empty containers; returns and the master only
//                   when they feed F. A cable from a group's, a return's or the master's SOURCE (a sum of other tracks)
//                   brings in what reaches that sum (AU.app H3): its CONTRIBUTORS (the tracks whose output goes to the
//                   group: its children on their default output, a track routed to it; that send to the return; that
//                   play into the master), recursively (a contributor that is itself a sum brings its own), each with
//                   its whole mixer (volume, pan, mute, sends to kept returns, output, Track Delay, their lanes and the
//                   cables into it; solo is cleared: a render never follows a solo). F itself can be one (its output
//                   reaches a sum that feeds its own blocks): then its mixer is part of its own contribution. Otherwise
//                   normalised: what F's own contribution cannot depend on is cleared (names, colours, mixers: volume,
//                   pan, mute, solo, sends, output, Track Delay; arm, monitor and inputs stay; mixer lanes, frozen
//                   flags, cables into a mixer from another track, the loop, locators, punch and record settings,
//                   samples no kept clip plays, AF.0: take lanes that do not play), so editing those never re-renders.
//                   AF.0: of the project's tunings and grooves only those the kept tracks and their clips resolve to
//                   (through groups, the default tuning, the Master groove; a groove that is off counts as none), with
//                   their lanes from any track; each kept track names its own, its ancestors none. planDocument also
//                   clears what cannot be heard inside the shared subtrees (names, colours, panels, editor sizes, a
//                   clip's display signature: "What cannot be heard" in freeze_service.cpp). The KEY is (engine rate, the
//                   executable's identity (jit::binaryHash, L7: a new build re-renders), a hash of the tempo map, of the
//                   tunings, of the whole render document as saved (doc::serializeProject; FNV-1a 64)): a tempo or
//                   tuning edit, or an edit of what feeds F (a cable from another track into F's blocks, an upstream
//                   block's knob, a contributor's fader), makes it stale (QUESTIONS Q252). L7: the key also folds in each
//                   kept sample file's size and last write time (a stat per file, on the service thread), so a WAV
//                   overwritten in place re-renders at the next sync. Range: song tick 0 to the last kept clip's end
//                   (at least a beat), plus the tail.
//   renderTrackOwn  the render core (FZ.4's bounce reuses it): a private link of the render document (makeOfflineLink,
//                   LinkConfig::captureOwn = F: F lowers live and exports its own sum as bus "<id>:own"), one renderPass
//                   of that bus over the range with a tail until −90 dBFS (kFreezeTailSeconds max), PDC-trimmed (file
//                   frame k = song sample k), 32-bit float WAV (RF64 past 4 GiB, M2) written to `<file>.part` and renamed
//                   when complete. A cancel or an error leaves no file.
//   FreezeService   per frozen track: the render document, the key, the cache lookup, one background thread (below normal
//                   priority) that plans and renders; status and progress. Not RT-safe; the thread never touches the
//                   playing engine.
//
// Threads (AU.app H3): sync() on the UI thread builds each frozen track's render document and compares it with the last
// one (shared subtrees compare by address: one cheap compare per edit, no serialisation). Only a different document (or
// rate, or folder) queues a job and drops the older one; the job runs on the service thread kFreezeDebounceSeconds after
// the last edit: planned first (the serialisation and the key), then the cache is looked up, then (on a miss) rendered.
// Planning comes before any render, so a load's cache hits never wait behind a render. A document that differs makes the
// track's render stale at once (it plays live: what feeds it changed), unless it equals the document the render was made
// from (an undo). A move of the folder alone (Save As) keeps the render playing: the job copies its WAV and `.json` into
// the new folder on the service thread (M6) and the track switches to the copy. A render that replaces a playing one keeps
// the old one in its slot until the new file is loaded (the link).
//
// Cache (D3, SPEC §12: deletable): `<project>/cache/freeze/<track id>-<rate>-<hex>.wav` (the content and the executable
// in the hex; the rate in the name, H2: a rate change never renders onto the path of the render that plays) and
// `<track id>.json` (the key, the file, frames, channels, rate); an untitled project's live in its Unsaved folder's
// `cache/freeze`. On load (or any sync) a frozen track whose `.json` matches its key and whose WAV exists plays it without
// rendering; deleting cache/ re-renders. A superseded render's WAV is deleted when replaced (best effort: a file the pool
// still streams stays), and the first job in a folder sweeps it (M5): the app's renders and `.part` files that no `.json`
// names and nothing uses, an hour old at least, are deleted (freeze_cache.h "Strays"), unless another pqdaw runs. Files are content-named, so a render never overwrites a file a playing image may read. The files
// of a track that is no longer frozen stay for an undo; once the project is opened again, old ones go (trimUnused).

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "pq/app/freeze_cache.h"
#include "pq/app/main_thread_calls.h"
#include "pq/app/plugin_pool.h"
#include "pq/core/result.h"
#include "pq/core/time.h"
#include "pq/document/model.h"

namespace pq::app {

inline constexpr double kFreezeTailSeconds = 30.0;     // the tail after the last clip (until −90 dBFS for a second)
inline constexpr double kFreezeDebounceSeconds = 0.25; // a re-render after an edit waits this long for the next edit

struct FreezeKey {
  uint32_t rate = 0;      // the engine rate (Hz) the render plays at
  uint64_t engine = 0;    // L7: the executable that renders (jit::binaryHash)
  uint64_t tempo = 0;     // FNV-1a 64 of the tempo map (as saved)
  uint64_t tunings = 0;   // ... of the tuning list
  uint64_t content = 0;   // ... of the whole render document (tempo and tunings included)
  uint64_t samples = 0;   // L7: the kept sample files' sizes and write times
  friend bool operator==(const FreezeKey&, const FreezeKey&) = default;
};
std::string hex64(uint64_t v);  // 16 lower-case hex digits

struct FreezePlan {
  doc::Snapshot project;  // the render document (planFreeze above)
  Ticks to = 0;           // the range's end (from 0)
  FreezeKey key;
};
// Any thread (pure; it serialises the render document, so the service calls it off the UI thread). Errors: `track` is
// not an active MIDI / audio track of `p`, a serialization error.
Result<FreezePlan> planFreeze(const doc::Project& p, doc::TrackId track, double rate);
// The render document only (no key): what planFreeze renders and hashes. nullopt: no such frozen-able track.
std::optional<doc::Project> freezeDocument(const doc::Project& p, doc::TrackId track);
// AF.0: what a sync looks up in a project, built once for all its frozen tracks (null: freezeDocument makes its own).
struct FreezeIndex {
  explicit FreezeIndex(const doc::Project& p);
  std::unordered_map<uint32_t, const doc::Track*> track, parent;  // by track id (parent null: top level, return, master)
  std::vector<const doc::Track*> all;                             // tree order
  std::vector<const doc::LanePtr*> slotLanes;                     // the tunings' and grooves' lanes, wherever they live
  const std::unordered_map<uint32_t, const doc::Track*>& owner() const;  // device id → its track (made when asked)
  // The cables with their target on a track (its blocks, its mixer or its Audio In), in document order, then the ones its
  // Send X / Return X blocks stand for (FZ.5: doc::busCables; `stored` false). Made when asked.
  const std::vector<const doc::Wire*>& into(const doc::Track* t) const;
  bool stored(const doc::Wire* w) const noexcept { return bus_.empty() || w < bus_.data() || w >= bus_.data() + bus_.size(); }
  const doc::Track* sourceOf(const doc::Wire& w) const;  // null: none
  const doc::Track* targetOf(const doc::Wire& w) const;
  // The tracks the cables that differ from project `q`'s end on, in either project (found once per `q`'s cable list;
  // sorted ids). Null: too many differ.
  const std::vector<uint32_t>* rewired(const doc::Project& q) const;
private:
  mutable const doc::WireList* rewiredFrom_ = nullptr;
  mutable std::optional<std::vector<uint32_t>> rewired_;
  const doc::Project& p_;
  mutable std::unordered_map<const doc::Track*, std::vector<const doc::Wire*>> into_;
  mutable std::vector<doc::Wire> bus_;
  mutable bool wired_ = false;
  mutable std::unordered_map<uint32_t, const doc::Track*> owner_;
};
// AF.0: what a render document was made from. While these say the same in a newer snapshot, so does its render document,
// and freezeDocument need not run: an edit anywhere else costs a frozen track a few pointer compares.
struct FreezeSource {
  doc::Snapshot from;                      // keeps every address below alive
  std::vector<const doc::Track*> kept;     // F and what feeds it
  std::vector<const doc::Track*> parents;  // ... their ancestors
  std::vector<const doc::AutomationLane*> lanes;     // every tuning's and groove's lane of the project
  bool sums = false;                       // it depends on other tracks' mixers or routing: always compared in full
  // Whether that holds in `s` (then this is made to name `s`'s objects).
  bool unchangedIn(const doc::Snapshot& s, const FreezeIndex& ix);
};
std::optional<doc::Project> freezeDocument(const doc::Project& p, doc::TrackId track, const FreezeIndex& ix,
                                           FreezeSource* source);
// Whether two render documents freezeDocument made (of any snapshots) are heard the same: equal but for what
// planDocument clears. Subtrees shared by address are not looked into.
bool sameRenderDocument(const doc::Project& a, const doc::Project& b);
// Where the range of a render document's render ends (it begins at 0): after the last clip a kept track plays, as its groove
// plays it, at least a beat.
Ticks renderEnd(const doc::Project& renderDocument);
// The plan of a render document freezeDocument made (its range and key; `projectDir` resolves relative sample paths).
Result<FreezePlan> planDocument(doc::Snapshot renderDocument, double rate, const std::string& projectDir = {});
// A render's cache file name: "<track>-<rate>-<16 hex digits>.wav".
std::string freezeFileName(doc::TrackId track, const FreezeKey& key);

struct OwnRenderRequest {
  doc::Snapshot project;  // a document with `track` in it (planFreeze's, or the whole project)
  doc::TrackId track;
  Ticks from = 0, to = 0;
  double tailMaxSeconds = kFreezeTailSeconds;  // 0: exactly [from, to)
  double rate = 48000.0;
  std::filesystem::path file;  // the WAV (32-bit float); written as `<file>.part` first
  std::string projectDir;      // resolves project-relative sample paths
  uint64_t chanceSeed = 0;
  bool jit = true;             // makeOfflineLink's
  const std::atomic<bool>* cancel = nullptr;
  std::atomic<float>* progress = nullptr;  // 0 … 1 (the range and the tail's maximum)
  // VP.5 (Q332): the plugin states the render's instances start from (the live ones, taken on the main thread; null:
  // the saved ones) and the main-thread queue their lifecycle calls run through (makeOfflineLink's OfflinePlugins).
  std::shared_ptr<const PluginStates> pluginStates;
  MainThreadCalls* pluginMainThread = nullptr;
};
struct OwnRender {
  uint64_t frames = 0;   // in the file
  uint32_t channels = 0;
  float peak = 0.0f;
  bool cancelled = false;  // nothing written
};
// The render core (see the file comment). Any thread but the audio thread; blocks for the compile and the render.
Result<OwnRender> renderTrackOwn(const OwnRenderRequest& rq);

// AF.2 (docs/plans/AF.md): the render a sleeping track plays. It stands in for the live track at any moment, so it is the
// own bus untrimmed (its latency stays in it: file frame k = what the bus holds at song sample k, or `from` + k), and
// without a range [from, to) it is the whole song and its tail. With one it is one lap of that loop, rendered until two
// laps that follow each other agree: CP.10: over the whole lap below kSleepAgreeDb, and in no 50 ms above kSleepAgreeWorstDb.
// Both are levels of the difference against the track's own sound in the same stretch (the lap, those 50 ms), not against
// the song or full scale: a tail that is wrong in a quiet passage stands out there. Error (no file) if none do within kSleepLapSeconds of
// laps or kSleepLapsMin laps, whichever is longer. `unheard` (a muted track, only its meters move): lap 2 as it is. The laps go through two temporary files, not through memory.
inline constexpr double kSleepAgreeDb = -60.0;
inline constexpr double kSleepAgreeWorstDb = -40.0;
inline constexpr uint32_t kSleepLapsMin = 8;
inline constexpr double kSleepLapSeconds = 120.0;
// AF.3: the sleeping tracks' folder ("Sleeping tracks' folder" below).
inline constexpr uint64_t kSleepDiskBytes = 2ull << 30;     // what its renders may take together, unless told otherwise
inline constexpr uint64_t kSleepLeastFree = 5ull << 30;     // no render that would leave the disk less than this
struct SleepRenderStats {
  uint32_t laps = 0;           // rendered (loop)
  double differenceDb = -300;  // the last two laps' worst 50 ms, against the track's sound in them (loop)
  double lapDb = -300;         // CP.10: the same over the whole lap
  double seconds = 0.0;        // song seconds rendered
  bool unsettled = false;      // CP.6a: it failed because no two laps agreed
};
// `pause`: called between blocks; it returns when the render may go on. True: it is given up (as cancelled).
Result<OwnRender> renderTrackAsHeard(const OwnRenderRequest& rq, bool loop, bool unheard = false,
                                     SleepRenderStats* stats = nullptr, const std::function<bool()>& pause = {});

// What the track header shows (FZ.3) and the link reports.
enum class FreezeState : uint8_t {
  None,       // not frozen (or not an active MIDI / audio track)
  Rendering,  // a render for the current key is queued or running (the track plays live, or an older render in place)
  Ready,      // the current key's render plays
  Failed,     // the render failed (`error`); the track plays live until an edit re-plans it
};
struct FreezeStatus {
  FreezeState state = FreezeState::None;
  float progress = 0.0f;  // Rendering: 0 … 1
  bool waiting = false;   // Rendering: queued, it has not begun
  std::string error;      // Failed
};

// TB.5: the services of the open projects, whose sleep renders are in one folder. `folder` is taken before any service's own
// mutex. It is held from a cache look-up until the file found counts as used, and from the question whether a file is used
// to its removal.
class FreezeService;
struct SleepFolderUsers {
  std::mutex folder;
  std::vector<const FreezeService*> services;  // under `folder`
  std::set<std::string> writing;               // under `folder`: the files being rendered (one writer each)
};

class FreezeService {
public:
  struct Options {
    double rate = 48000.0;
    bool jit = true;
    uint64_t chanceSeed = 0;
    // Called on the render thread when a result waits for takeResults() (the link posts it to the UI thread). May be null.
    std::function<void()> notify;
    // VP.5 (Q332): a render whose document has plugin devices takes their live states (`capturePlugins`, run on the
    // main thread through `pluginMainThread` when the job is planned: AF.0, their content names are in the key, so the
    // states hashed are the states rendered) and makes its instances there. Null: the
    // saved states, instances on the service thread. With a queue, the main thread drains it while it waits for the
    // service (waitIdle, the destructor).
    MainThreadCalls* pluginMainThread = nullptr;
    std::function<PluginStates(const std::vector<doc::DeviceId>&)> capturePlugins;
    // AF.3: the free bytes of the disk a folder is on (null: the file system's answer; tests).
    std::function<uint64_t(const std::filesystem::path&)> freeBytes;
    // TB.5: shared by the services that share a folder of sleep renders (the open projects). Null: this one alone.
    std::shared_ptr<SleepFolderUsers> sleepUsers;
    FreezeCacheRules unused;  // trimUnused's and the sweep's
  };
  // A render the link publishes: the file of the track's newest finished render (current or stale).
  struct Render {
    doc::TrackId track;
    std::string path;      // absolute, UTF-8
    uint64_t frames = 0;
    uint32_t channels = 0;
    uint32_t rate = 0;     // the file's
    uint32_t clipId = 0;   // unique per render (the audio image keeps a playing clip by id)
    bool current = false;  // made for the track's current key: the track may play it
  };

  explicit FreezeService(Options o);
  ~FreezeService();  // cancels every render, joins the thread
  FreezeService(const FreezeService&) = delete;
  FreezeService& operator=(const FreezeService&) = delete;

  // UI thread. The frozen tracks of `s`: each one's render document is compared with the last (see "Threads" above); a
  // different one (or rate, or `cacheDir`: `<dir>/cache/freeze`) queues a job (plan, cache lookup, render on a miss);
  // tracks no longer frozen are dropped (their jobs cancelled). `reset`: a new document (every entry dropped first).
  // Returns true when a track's render or whether it plays changed (the link republishes its audio and frozen slots).
  bool sync(const doc::Snapshot& s, const std::string& cacheDir, const std::string& projectDir, bool reset);
  // UI thread: takes the jobs that ended (a render, a cache hit, a copy, a failure); true when a track's file changed.
  bool takeResults();
  // UI thread (AF.0): these plugins' own state may have changed (an edit in the editor, a preset). The tracks whose
  // render has them are planned again after the debounce; the render in place plays on until the key turns out different.
  void pluginsChanged(const std::vector<doc::DeviceId>& devices);
  // UI thread: the sample rate changed (every render is stale; the next sync queues the jobs).
  void setRate(double rate);
  // UI thread: the project is behind another one, so a hold (holdSleepRenders) may last for hours. A held render that runs stands
  // still, but not in the way: while this is on, or when a frozen track asks for its render, it is given up, and rendered anew
  // once nothing holds it.
  void setBehind(bool on);

  // AF.2 (UI thread): sleeping tracks' renders (renderTrackAsHeard), beside the frozen tracks' and never touching them:
  // the same thread (one render at a time, frozen tracks first) and key (which also names the range). `document`:
  // freezeDocument's. A new request for a track replaces its last.
  // AF.3, Sleeping tracks' folder: a folder of their own, one for all projects (`dir`), so nothing in it is ever needed by
  // a project, its undo history or a frozen track: any file no track plays may go. `<track>-<rate>-<hex>.wav`, named by its
  // key, and a `.json` of the same name whose write time says when the render was last asked for. Before a render the least
  // recently used go until it fits into setSleepLimit's bytes; it fails when it cannot fit, or when it would leave the disk
  // less than kSleepLeastFree.
  struct SleepRequest {
    doc::TrackId track;
    doc::Snapshot document;
    bool loop = false, unheard = false;
    Ticks from = 0, to = 0;  // loop
    std::string dir, projectDir;
  };
  struct SleepResult {
    Render file;             // ok
    bool ok = false;
    bool cached = false;     // found, not rendered
    std::string error;
    SleepRenderStats stats;
    double renderSeconds = 0.0;
  };
  void requestSleepRender(SleepRequest rq);
  void dropSleepRender(doc::TrackId track);  // cancels it and lets its file go (it stays in the cache)
  std::vector<SleepResult> takeSleepResults();
  bool sleepRuns(doc::TrackId track) const;        // AF.5: it is being rendered, or has been: not queued, not held
  float sleepProgress(doc::TrackId track) const;   // 0 … 1; 0: none runs
  // While held, no sleep render goes on (tracks are waking: the CPU is theirs). Any thread.
  void holdSleepRenders(bool on);
  void setSleepLimit(uint64_t bytes);
  // On the service thread: counts the folder's renders, deletes what is over the limit; `clear`: every file no track plays
  // (one that is still being read is tried again for some seconds).
  void tidySleepRenders(const std::string& dir, bool clear);
  std::optional<uint64_t> sleepBytes() const;  // what they take, as last counted (any thread; nullopt: not counted yet)

  // UI thread, right after the sync of a project that was opened (its undo history is empty): on the service thread, after
  // the jobs that wait, the old renders of its folder that nothing uses are deleted, once (pq/app/freeze_cache.h).
  void trimUnused(const std::string& projectDir);

  bool empty() const;                                  // no frozen track (any thread)
  std::vector<Render> renders() const;                 // UI thread: the files to publish
  FreezeStatus status(doc::TrackId track) const;       // any thread
  // Differs after every change, and with every percent a frozen track's running render gets on. One atomic read or two while
  // none runs.
  uint64_t generation() const;
  // Paths that stopped being a track's file since the last call (UI thread): the link forgets their loads.
  std::vector<std::string> takeSuperseded();
  // Waits until no render is queued or running (true), at most `timeoutSeconds`. Any thread but the render thread.
  bool waitIdle(double timeoutSeconds);
  struct Stats {
    uint64_t synced = 0;     // render documents that differed from the last (a job queued; UI thread)
    uint64_t compared = 0;   // AF.0: render documents made and compared (the rest: FreezeSource::unchangedIn)
    uint64_t planned = 0;    // render documents serialised and hashed (the service thread)
    uint64_t cacheHits = 0;  // files found for a key without rendering (a `.json` hit, or a copy into a new folder)
    uint64_t swept = 0;      // stray files deleted from cache folders (M5)
    uint64_t unused = 0;     // files trimUnused deleted
    uint64_t started = 0, finished = 0, cancelled = 0, failed = 0;
  };
  Stats stats() const;

private:
  struct Job {
    doc::TrackId track;
    FreezePlan plan;            // plan.project: the render document (when queued); the range and key: the service's
    uint32_t rate = 0;
    std::filesystem::path dir;  // <cache>/freeze
    std::string projectDir;
    double due = 0.0;           // steady seconds: not before
    std::shared_ptr<const PluginStates> states;  // AF.0: the plugins' live states the key names (null: the saved ones)
    bool captured = false;      // ... taken, or being taken
    bool again = false;         // a plugin's state changed since: plan again when this job has ended
    bool planned = false;       // planned, nothing to reuse: it renders next
    bool sleep = false, loop = false, unheard = false;  // AF.2: a sleeping track's
    Ticks from = 0, to = 0;                      // ... its loop
    bool cached = false;
    SleepRenderStats sleepStats;
    double renderSeconds = 0.0;
    std::atomic<bool> cancel{false};
    bool gaveUp = false;        // AF.2: a held sleep render that let another go first (service thread)
    std::atomic<float> progress{0.0f};
    // Result (service thread -> takeResults).
    bool done = false, ok = false;
    std::string error;
    std::string path;
    OwnRender out;
  };
  struct Entry {
    doc::Snapshot doc;              // the render document synced last (the cheap compare)
    FreezeSource source;            // AF.0: what it was made from
    uint32_t rate = 0;              // ... at this rate
    std::filesystem::path dir;      // ... into this folder
    std::shared_ptr<Job> job;       // queued or running for `doc`
    std::optional<Render> file;     // the newest render (current: the track plays it)
    doc::Snapshot fileDoc;          // the render document `file` was made from
    FreezeKey fileKey;
    std::string error;              // the last job's
    std::string projectDir;         // the last sync's
    bool pluginsMoved = false;      // AF.0: a plugin's state may differ from the one `file` was made with
  };
  struct Unused {  // (under mutex_)
    std::string projectDir;
    std::vector<doc::Snapshot> docs;  // the opened document and what it became until the folder is looked through
  };
  void plan(Entry& e, const doc::Snapshot& s, const FreezeIndex& ix, const doc::Track& t, const std::string& cacheDir,
            const std::string& projectDir, bool fresh);
  void queue(Entry& e, doc::TrackId id, const std::string& projectDir, double delay);
  void dropJob(Entry& e);
  bool fileInUse(const std::string& path) const;  // a track's file (never deleted)
  bool usedByAny(const std::string& path) const;  // TB.5: ... or one of another open project (sleepUsers->folder held, mutex_ not)
  void workerMain();
  void planJob(const std::shared_ptr<Job>& job);    // service thread, mutex_ not held
  void renderJob(const std::shared_ptr<Job>& job);  // service thread, mutex_ not held
  void finish(const std::shared_ptr<Job>& job);     // mutex_ held: the job ends (to results_)
  void deliver(const std::shared_ptr<Job>& job);    // mutex_ held: its result, to who asked for it
  bool pauseSleep(Job& job);                        // service thread, mutex_ not held: renderTrackAsHeard's `pause`
  void sweep(const std::filesystem::path& dir, bool shared = false);  // service thread, mutex_ not held (M5)
  // AF.3, service thread, mutex_ not held.
  uint64_t trimSleep(const std::filesystem::path& dir, uint64_t limit, bool clear = false, size_t* left = nullptr);
  Status roomForSleep(const Job& job);
  bool anotherServiceIn(const std::filesystem::path& projectDir) const;  // another open project's, by its last sync
  void trimUnusedNow(const Unused& u);              // service thread, mutex_ not held
  void bump() noexcept { gen_.fetch_add(1, std::memory_order_acq_rel); }

  Options opt_;
  mutable std::mutex mutex_;  // entries_, jobs_, results_, superseded_, stats_
  std::condition_variable cv_;
  std::map<uint32_t, Entry> entries_;  // by track id (UI thread writes, under mutex_)
  std::deque<std::shared_ptr<Job>> jobs_;
  std::shared_ptr<Job> running_;
  std::vector<std::shared_ptr<Job>> results_;
  struct SleepEntry {
    std::shared_ptr<Job> job;  // queued, running or waiting to be taken
    std::string path;          // the file it plays
  };
  std::map<uint32_t, SleepEntry> sleeps_;               // AF.2, by track id (under mutex_)
  std::vector<std::shared_ptr<Job>> sleepResults_;
  std::atomic<bool> holdSleep_{false};  // (written under mutex_)
  bool behind_ = false;                 // under mutex_
  std::atomic<uint64_t> sleepLimit_{kSleepDiskBytes};
  static constexpr uint64_t kNotCounted = ~0ull;
  std::atomic<uint64_t> sleepBytes_{kNotCounted};
  struct Tidy {  // (under mutex_)
    std::filesystem::path dir;
    bool clear = false;
    double due = 0.0;
    int tries = 0;
  };
  std::optional<Tidy> tidy_;
  bool tidying_ = false;
  std::optional<Unused> unused_;
  doc::Snapshot synced_;   // the last sync's document and folder (under mutex_)
  std::string syncedDir_;
  std::vector<std::string> superseded_;
  Stats stats_;
  uint32_t nextClip_ = 0x80000000u;  // render clip ids: above every document id
  bool quit_ = false;
  std::vector<std::filesystem::path> swept_;  // the folders swept (service thread)
  std::thread worker_;  // started with the first job
  std::atomic<bool> workerDone_{false};  // VP.5: workerMain returned (the destructor drains the main-thread queue until)
  std::atomic<uint64_t> gen_{1};
  std::atomic<bool> freezing_{false};  // AF.5: a frozen track's render runs
};

}  // namespace pq::app
