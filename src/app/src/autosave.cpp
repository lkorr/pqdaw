// Autosave (AS.1): see pq/app/autosave.h.
#include "pq/core/file_io.h"
#include "pq/app/autosave.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <ctime>
#include <fstream>
#include <sstream>
#include <utility>

#include <nlohmann/json.hpp>

#include "pq/app/plugin_pool.h"
#include "pq/app/recording.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/serialize.h"
#include "pq/views/view_context.h"

namespace pq::app {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

Status ioError(std::string msg) { return Error{ErrorCode::Io, std::move(msg), {}}; }

// autosave.json, atomically: written to a temporary file, flushed, renamed over the old one.
Status writeMeta(const fs::path& dir, const AutosaveMeta& m) {
  json j = json::object();
  j["originDir"] = m.originDir;
  j["recordingsDir"] = m.recordingsDir;
  j["name"] = m.name;
  j["savedAt"] = m.savedAt;
  j["originMtime"] = m.originMtime;
  const fs::path file = dir / pathFromUtf8(kAutosaveMetaFileName);
  const fs::path tmp = fs::path(file).concat(L".tmp");
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return ioError("cannot write " + genericUtf8Of(tmp));
    out << j.dump(2, ' ', false, json::error_handler_t::replace) << "\n";
    out.flush();
    if (!out) return ioError("cannot write " + genericUtf8Of(tmp));
  }
  if (HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
      h != INVALID_HANDLE_VALUE) {
    FlushFileBuffers(h);
    CloseHandle(h);
  }
  if (!MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
    const DWORD err = GetLastError();
    std::error_code ec;
    fs::remove(tmp, ec);
    return ioError("cannot replace " + genericUtf8Of(file) + " (error " + std::to_string(err) + ")");
  }
  return Ok{};
}

AutosaveMeta metaOf(const views::ViewContext& ctx) {
  AutosaveMeta m;
  m.originDir = ctx.projectDir();
  if (m.originDir.empty()) m.recordingsDir = ctx.unsavedRecordingDir();
  m.name = ctx.projectName();
  return m;
}

}  // namespace

int64_t fileUnixTime(const fs::path& file) {
  std::error_code ec;
  const fs::file_time_type t = fs::last_write_time(file, ec);
  if (ec) return 0;
  const auto sys = std::chrono::clock_cast<std::chrono::system_clock>(t);
  return std::chrono::duration_cast<std::chrono::seconds>(sys.time_since_epoch()).count();
}

bool autosaveSupersedesOrigin(const AutosaveMeta& m) {
  if (m.originDir.empty()) return true;
  const int64_t t = fileUnixTime(pathFromUtf8(m.originDir) / "project.pqd");
  return t == 0 || t <= m.originMtime;  // M10: the origin's clock against itself
}

Result<AutosaveMeta> readAutosaveMeta(const fs::path& autosaveDir) {
  const fs::path file = autosaveDir / pathFromUtf8(kAutosaveMetaFileName);
  std::ifstream in(file, std::ios::binary);
  if (!in) return Error{ErrorCode::NotFound, "no " + genericUtf8Of(file), {}};
  std::ostringstream ss;
  ss << in.rdbuf();
  const json j = json::parse(ss.str(), nullptr, false);
  if (j.is_discarded() || !j.is_object()) return Error{ErrorCode::Parse, genericUtf8Of(file) + ": not a JSON object", {}};
  AutosaveMeta m;
  auto str = [&](const char* k, std::string& out) {
    const auto f = j.find(k);
    if (f == j.end() || !f->is_string()) return false;
    out = f->get<std::string>();
    return true;
  };
  auto num = [&](const char* k, int64_t& out) {
    const auto f = j.find(k);
    if (f == j.end() || !f->is_number_integer()) return false;
    out = f->get<int64_t>();
    return true;
  };
  if (!str("originDir", m.originDir) || !str("recordingsDir", m.recordingsDir) || !str("name", m.name) ||
      !num("savedAt", m.savedAt) || !num("originMtime", m.originMtime))
    return Error{ErrorCode::Parse, genericUtf8Of(file) + ": a field is missing or has the wrong type", {}};
  return m;
}

Autosaver::Autosaver(fs::path dir, fs::path root, bool threaded, AutosavePolicy policy)
    : dir_(std::move(dir)), root_(std::move(root)), threaded_(threaded), policy_(policy) {}

Autosaver::~Autosaver() {
  if (thread_.joinable()) {
    {
      std::lock_guard lk(mutex_);
      stop_ = true;
    }
    wake_.notify_one();
    thread_.join();  // the worker runs the pending job first
  } else {
    while (pump()) {
    }
  }
}

double Autosaver::tick(views::ViewContext& ctx, double now) {
  if (const uint64_t e = errors_.load(std::memory_order_relaxed); e != errorsShown_) {
    errorsShown_ = e;
    if (const std::string why = lastError(); !why.empty()) ctx.setStatus("Autosave failed: " + why);
  }
  if (const uint64_t u = unreadables_.load(std::memory_order_relaxed); u != unreadableShown_) {  // AQ.4: once per message
    unreadableShown_ = u;
    if (const std::string why = lastUnreadable(); !why.empty())
      ctx.setStatus("One item of this project will be left out when it is opened again (" + why + "): please report it (F12)");
  }
  // H1: a write made while the context held a recovered session's autosave holds the recovered edits now.
  if (const uint64_t held = ctx.heldRecovery(); held != 0 && recoveryWritten_.load(std::memory_order_acquire) == held)
    ctx.releaseRecovery(held);
  recovery_ = ctx.heldRecovery();
  // L1: the outcome of the write in flight. A failure is retried (the document is no longer "written").
  if (const uint64_t o = outcome_.load(std::memory_order_acquire); inFlight_ && (o >> 1) == submitted_) {
    inFlight_ = false;
    if ((o & 1u) == 0) {
      written_ = nullptr;
      retryAt_ = now + policy_.quietSeconds;
    }
  }
  const doc::Snapshot& cur = ctx.doc();
  const doc::Snapshot& saved = ctx.savedSnapshot();
  const bool on = ctx.viewPrefs().autosave;
  const uint64_t rev = ctx.pluginStateRev();  // AU.2: a plugin's own state changes outside the snapshot
  const bool pluginDirty = ctx.pluginStateDirty();
  // Idle: nothing changed since the last tick and nothing is waiting.
  if (cur == seen_ && rev == revSeen_ && saved == savedSeen_ && pluginDirty == pluginDirtySeen_ && dirtySince_ < 0 &&
      on == on_ && retryAt_ < 0)
    return inFlight_ ? kOutcomePollSeconds : -1.0;
  on_ = on;
  pluginDirtySeen_ = pluginDirty;
  if (cur != seen_ || rev != revSeen_) {
    seen_ = cur;
    revSeen_ = rev;
    lastChange_ = now;
  }
  savedSeen_ = saved;
  // Nothing worth keeping: the saved file holds it (or autosave is off).
  if (!on || (cur == saved && !pluginDirty)) {
    if (exists_) discard();
    dirtySince_ = -1.0;
    retryAt_ = -1.0;
    return -1.0;
  }
  if (cur == written_ && rev == revWritten_) {
    dirtySince_ = -1.0;
    return inFlight_ ? kOutcomePollSeconds : -1.0;
  }
  if (dirtySince_ < 0) dirtySince_ = now;
  if (ctx.store().inGesture()) return -1.0;  // its commit (or cancel) presents a frame, which ticks again
  const double due = std::max(std::min(lastChange_ + policy_.quietSeconds, dirtySince_ + policy_.maxSeconds), retryAt_);
  if (now < due) return due - now;
  revWritten_ = rev;
  submit(ctx.settledDoc(), ctx.store().view(), metaOf(ctx), ctx.capturePluginStates());  // VS.5; VP.4b: the plugins' states now
  return kOutcomePollSeconds;  // L1: back for its outcome
}

Result<bool> Autosaver::saveNow(views::ViewContext& ctx) {
  (void)ctx.settledDoc();  // VS.5: strokes that are still being worked out too, some 0.2 s: what was painted is an unsaved change
  if (ctx.doc() == ctx.savedSnapshot() && !ctx.pluginStateDirty()) return false;
  recovery_ = ctx.heldRecovery();
  revWritten_ = ctx.pluginStateRev();
  submit(ctx.doc(), ctx.store().view(), metaOf(ctx), ctx.capturePluginStates());
  flush();
  if (std::string why = lastError(); !why.empty()) return Error{ErrorCode::Io, std::move(why), {}};
  return true;
}

void Autosaver::submit(doc::Snapshot p, doc::ViewState view, AutosaveMeta meta, PluginStates plugins) {
  written_ = p;
  exists_ = true;
  dirtySince_ = -1.0;
  retryAt_ = -1.0;
  inFlight_ = true;
  post(Job{JobKind::Write, std::move(p), std::move(view), std::move(meta), std::move(plugins), recovery_, ++submitted_});
}

void Autosaver::discard() {
  written_ = nullptr;
  exists_ = false;
  post(Job{JobKind::Discard, nullptr, {}, {}});
}

void Autosaver::close() {
  written_ = nullptr;
  exists_ = false;
  post(Job{JobKind::Close, nullptr, {}, {}});
  flush();
}

void Autosaver::post(Job j) {
  std::optional<Job> replaced;  // released after the lock (it may hold the last reference to an old snapshot)
  {
    std::lock_guard lk(mutex_);
    replaced = std::exchange(pending_, std::move(j));
    if (threaded_ && !thread_.joinable()) thread_ = std::thread([this] { workerMain(); });
  }
  if (threaded_) wake_.notify_one();
}

bool Autosaver::pump() {
  std::optional<Job> j;
  {
    std::lock_guard lk(mutex_);
    j = std::exchange(pending_, std::nullopt);
  }
  if (!j) return false;
  run(*j);
  return true;
}

void Autosaver::flush() {
  if (!threaded_) {
    while (pump()) {
    }
    return;
  }
  std::unique_lock lk(mutex_);
  idle_.wait(lk, [this] { return !pending_ && !busy_; });
}

uint64_t Autosaver::writes() const {
  std::lock_guard lk(mutex_);
  return writes_;
}

std::string Autosaver::lastError() const {
  std::lock_guard lk(mutex_);
  return lastError_;
}

std::string Autosaver::lastUnreadable() const {
  std::lock_guard lk(mutex_);
  return lastUnreadable_;
}

void Autosaver::workerMain() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  std::unique_lock lk(mutex_);
  for (;;) {
    wake_.wait(lk, [this] { return stop_ || pending_.has_value(); });
    if (pending_) {
      Job j = std::move(*pending_);
      pending_.reset();
      busy_ = true;
      lk.unlock();
      run(j);
      j = Job{};  // the snapshot goes before the lock is taken again
      lk.lock();
      busy_ = false;
      idle_.notify_all();
      continue;
    }
    if (stop_) return;
  }
}

void Autosaver::run(Job& j) {
  Status s = Ok{};
  Status readable = Ok{};  // AQ.4
  switch (j.kind) {
    case JobKind::Write: {
      std::error_code ec;
      fs::create_directories(dir_, ec);
      // VP.4b: the plugins' states beside it, named by the autosaved project. AU.2: the older states are pruned only
      // after the new project file is written (a crash in between leaves the previous file with its states).
      auto keys = writePluginStates(genericUtf8Of(dir_), j.plugins);
      if (!keys) {
        s = keys.error();
        break;
      }
      const doc::Project saved = keys->empty() ? *j.project : doc::withPluginStates(*j.project, *keys);
      s = doc::saveProject(genericUtf8Of(dir_), saved, j.view);
      if (s) {
        j.meta.savedAt = static_cast<int64_t>(std::time(nullptr));
        j.meta.originMtime =
            j.meta.originDir.empty() ? 0 : fileUnixTime(pathFromUtf8(j.meta.originDir) / pathFromUtf8(doc::kProjectFileName));
        s = writeMeta(dir_, j.meta);
      }
      if (s) {
        prunePluginStates(genericUtf8Of(dir_), saved);
        readable = doc::checkSavedProject(genericUtf8Of(dir_));
      }
      break;
    }
    case JobKind::Discard:
    case JobKind::Close: {
      std::string why;
      (void)removeUnsavedFolder(dir_, root_, &why);
      if (!why.empty()) s = ioError(why);
      if (j.kind == JobKind::Close) {
        std::error_code ec;
        fs::remove(root_, ec);  // only when empty: recordings or another file keep it
      }
      break;
    }
  }
  std::lock_guard lk(mutex_);
  if (s) {
    if (j.kind == JobKind::Write) {
      ++writes_;
      if (j.recovery != 0) recoveryWritten_.store(j.recovery, std::memory_order_release);  // H1
      outcome_.store(j.seq << 1 | 1u, std::memory_order_release);
      const std::string why = readable ? std::string() : readable.error().message;
      if (why != lastUnreadable_) {
        lastUnreadable_ = why;
        unreadables_.fetch_add(1, std::memory_order_relaxed);
      }
    }
    lastError_.clear();
  } else {
    lastError_ = s.error().message;
    errors_.fetch_add(1, std::memory_order_relaxed);
    if (j.kind == JobKind::Write) outcome_.store(j.seq << 1, std::memory_order_release);  // L1: retried
  }
}

}  // namespace pq::app
