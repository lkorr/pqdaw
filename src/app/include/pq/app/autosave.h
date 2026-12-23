#pragma once

// Autosave (AS.1; docs/plans/RB.md "### AS.1", D6): the edited document is written, off the UI thread, into this run's
// Unsaved session folder — never into the user's project folder:
//
//   %LOCALAPPDATA%/pqdaw/Unsaved/<pid>-<unix time>/autosave/project.pqd    doc::saveProject (atomic: tmp + rename)
//                                                     /autosave.json  AutosaveMeta (atomic: tmp + rename)
//
// A crash leaves the session folder of a dead process behind (pq/app/recording.h findStaleUnsaved); AS.2 offers its
// autosave back at the next start (views::RecoverRecordingsPopover's Recover mode, ViewContext::recoverAutosave). Relative sample paths in the autosave are relative to AutosaveMeta::originDir (the
// project's folder), not to the autosave folder; an untitled document's recordings are referenced by their absolute
// paths inside its Unsaved recordings folder (AutosaveMeta::recordingsDir). Undo history is not kept. VP.4b (Q330): the
// plugin instances' states as they are at the write (ViewContext::capturePluginStates, taken on the UI thread) go into
// autosave/plugins/<key>.bin (only those: older ones are pruned) and the autosaved project names them
// (doc::withPluginStates); recovering it reads them from there (ViewContext::pluginStateFallbackDir). A plugin edit
// that changes no document value does not by itself start a write.
//
// Policy (tick(), polled by the shell after every presented frame and when its wake timer fires): the current snapshot
// is written when it differs from the last one written and from the saved one (ViewContext::savedSnapshot), no gesture
// is open, and either `quietSeconds` passed since the last change or `maxSeconds` since the document first differed
// from what was written (a long editing run is still saved once a minute). AU.app L1: a write that fails is retried
// `quietSeconds` after the failure (while the document still differs), with no edit needed; while a write is in flight
// tick() asks to look again shortly, so the outcome is seen without a frame. Once the document equals the saved one
// again (Save / Save As, New, Open, an undo back to the saved state) or ViewPrefs::autosave is off, a written autosave
// is deleted. A clean quit deletes it too (close()); a quit that never asked (an error exit) keeps it.
//
// Threads: tick / submit / discard / close on the UI thread. One worker thread (below-normal priority, started at the
// first job) runs the jobs: a single pending slot, latest wins (a discard replaces a pending write and a write a
// pending discard), jobs run one at a time in submission order. With `threaded` false (tests) jobs run in pump().
//
// AU.app H1: a write submitted while the context holds a recovered session's autosave (ViewContext::heldRecovery)
// releases it once it succeeded (the next tick): until then that autosave is the only copy of the recovered edits.
//
// CPU: an idle tick is a few pointer compares and two atomic loads (no change since the last tick: return). A write costs the
// UI thread a doc::ViewState copy; serialisation (≈ 45 ms for 100k notes) and the disk run on the worker.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "pq/core/result.h"
#include "pq/document/model.h"
#include "pq/document/store.h"

namespace pq::views {
class ViewContext;
}

namespace pq::app {

inline constexpr std::string_view kAutosaveFolderName = "autosave";       // inside the session folder
inline constexpr std::string_view kAutosaveMetaFileName = "autosave.json";  // beside its project.pqd

// autosave.json. Strings are UTF-8; times are unix seconds.
struct AutosaveMeta {
  std::string originDir;      // the project's folder; "" for an untitled document
  std::string recordingsDir;  // an untitled document's Unsaved recordings folder ("" when titled)
  std::string name;           // the display name (ViewContext::projectName: "Untitled" or the folder's name)
  int64_t savedAt = 0;        // when this autosave was written
  int64_t originMtime = 0;    // originDir/project.pqd's last write time when it was written (0: untitled / missing)
                              // (the origin's own clock: M10 compares the origin's mtime with it, never with savedAt)
  friend bool operator==(const AutosaveMeta&, const AutosaveMeta&) = default;
};
// Reads `autosaveDir`/autosave.json (NotFound when absent, Parse when malformed).
Result<AutosaveMeta> readAutosaveMeta(const std::filesystem::path& autosaveDir);
// A file's last write time in unix seconds (0 when it does not exist).
int64_t fileUnixTime(const std::filesystem::path& file);
// AS.2: an autosave is worth offering back: always for an untitled document; for a saved project only while its
// origin's project.pqd was not written after the autosave: missing, or last written at or before `originMtime` (AU.app
// M10: both times are the origin file's own, so a clock skew between this machine and a NAS never hides an autosave; a
// tie offers it: a lost edit costs more than a needless offer).
bool autosaveSupersedesOrigin(const AutosaveMeta& m);

struct AutosavePolicy {
  double quietSeconds = 10.0;  // written this long after the last change
  double maxSeconds = 60.0;    // ... or at the latest this long after the document first differed from the autosave
};

class Autosaver {
public:
  static constexpr double kOutcomePollSeconds = 0.25;  // L1: tick()'s wait while a write is in flight
  // `dir`: the autosave folder (<session>/autosave). `root`: the session folder; the delete goes through
  // removeUnsavedFolder(dir, root)'s guard and close() removes `root` itself when it is left empty.
  Autosaver(std::filesystem::path dir, std::filesystem::path root, bool threaded = true, AutosavePolicy policy = {});
  ~Autosaver();  // the pending job runs, then the thread stops (files are kept: close() deletes them)
  Autosaver(const Autosaver&) = delete;
  Autosaver& operator=(const Autosaver&) = delete;

  // UI thread. Applies the policy to `ctx` at monotonic time `now` (seconds): submits a write or a discard. Returns the
  // seconds after which the policy wants to look again although nothing changed (the shell's wake timer), or a negative
  // value when only a document change can make it act (a change presents a frame, which ticks). A write error is shown
  // once in the status line.
  double tick(views::ViewContext& ctx, double now);

  // AQ.21, UI thread: the app closes on an error. Writes the document as it is now, mid-gesture and with the preference
  // off too, late edits (doc::LateEdits) finished first, and waits for it. True: written; false: nothing was unsaved; an error: the write failed.
  Result<bool> saveNow(views::ViewContext& ctx);

  // UI thread: queues a write of `p` + `view` with `meta` (savedAt and originMtime are filled in by the worker) and the
  // plugin states `plugins` (VP.4b).
  using PluginStates = std::vector<std::pair<doc::DeviceId, std::vector<uint8_t>>>;
  void submit(doc::Snapshot p, doc::ViewState view, AutosaveMeta meta, PluginStates plugins = {});
  // UI thread: queues the autosave's delete.
  void discard();
  // UI thread, a clean quit: deletes the autosave, then `root` when empty; waits for it.
  void close();
  // Waits until no job is pending or running (threaded), or runs the pending one (not threaded).
  void flush();
  // Not threaded (tests): runs the pending job on this thread. True when one ran.
  bool pump();

  const std::filesystem::path& dir() const noexcept { return dir_; }
  uint64_t writes() const;      // successful writes so far
  std::string lastError() const;  // the last failed job's message ("" when the last job succeeded)
  // AQ.4: the last write is there but its file does not read as it is (doc::checkSavedProject): the reader's message.
  std::string lastUnreadable() const;

private:
  enum class JobKind : uint8_t { Write, Discard, Close };
  struct Job {
    JobKind kind = JobKind::Write;
    doc::Snapshot project;
    doc::ViewState view;
    AutosaveMeta meta;
    PluginStates plugins;   // VP.4b
    uint64_t recovery = 0;  // H1: ViewContext::heldRecovery() when it was submitted
    uint64_t seq = 0;       // L1: submit()'s count
  };
  void post(Job j);
  void run(Job& j);  // worker (or pump); no lock held
  void workerMain();

  const std::filesystem::path dir_, root_;
  const bool threaded_;
  const AutosavePolicy policy_;

  // UI thread: the policy's state.
  doc::Snapshot seen_;      // the snapshot the last tick saw
  doc::Snapshot savedSeen_;  // the saved snapshot the last tick saw
  doc::Snapshot written_;   // the snapshot last submitted (null: none since the last discard)
  uint64_t revSeen_ = 0, revWritten_ = 0;  // AU.2: ViewContext::pluginStateRev at the last tick / the last submit
  bool pluginDirtySeen_ = false;            // AU.2: ViewContext::pluginStateDirty at the last tick (a save clears it)
  bool exists_ = false;     // a write was submitted since the last discard
  bool on_ = true;          // ViewPrefs::autosave at the last tick
  double lastChange_ = 0;   // when the last tick saw `seen_` change
  double dirtySince_ = -1;  // when the document first differed from `written_` (< 0: it does not)
  uint64_t errorsShown_ = 0;
  uint64_t unreadableShown_ = 0;
  bool inFlight_ = false;      // L1: write `submitted_` was submitted and its outcome not seen yet
  uint64_t submitted_ = 0;
  double retryAt_ = -1;        // L1: a failed write is retried at the earliest then
  uint64_t recovery_ = 0;      // H1: what the next submit() stamps its job with (tick sets it)

  mutable std::mutex mutex_;
  std::condition_variable wake_, idle_;
  std::optional<Job> pending_;
  bool busy_ = false;  // a job runs
  bool stop_ = false;
  uint64_t writes_ = 0;
  std::atomic<uint64_t> errors_{0};  // failed jobs (tick reads it without the lock)
  std::atomic<uint64_t> unreadables_{0};  // AQ.4: how often lastUnreadable_ became another message
  std::atomic<uint64_t> outcome_{0};  // L1: the last write's seq << 1 | succeeded (tick reads it without the lock)
  std::atomic<uint64_t> recoveryWritten_{0};  // H1: the `recovery` of the last successful write
  std::string lastError_;
  std::string lastUnreadable_;
  std::thread thread_;
};

}  // namespace pq::app
