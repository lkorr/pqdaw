// Plugin scanning (VP.3): the child's describeFile / scanChildMain, the parent's file discovery, child processes with
// a timeout inside a kill-on-close job, and the (path, size, mtime) cache.

#include "pq/plugins/scanner.h"

#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>

#include <nlohmann/json.hpp>

#include "clap_instance.h"
#include "descriptor_json.h"
#include "pq/plugins/instance.h"
#include "vst3_instance.h"
#include "win_util.h"

namespace pq::plugins {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace detail {

std::wstring widen(std::string_view s) {
  if (s.empty()) return {};
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(n), L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
  return w;
}

std::string narrow(std::wstring_view w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(size_t(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

}  // namespace detail

using detail::narrow;
using detail::widen;

namespace {

constexpr int kCacheVersion = 2;  // VP.13a: + noteTuningVerified

std::string lowerExt(const fs::path& p) {
  std::string e = narrow(p.extension().wstring());
  std::transform(e.begin(), e.end(), e.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return e;
}

// The binary a plugin path loads: a .vst3 bundle's Contents/x86_64-win/<name>.vst3, else the file itself.
fs::path binaryOf(const fs::path& p) {
  std::error_code ec;
  if (fs::is_directory(p, ec)) return p / L"Contents" / L"x86_64-win" / p.filename();
  return p;
}

bool statFile(const fs::path& p, uint64_t& size, uint64_t& mtime) {
  WIN32_FILE_ATTRIBUTE_DATA a{};
  if (!GetFileAttributesExW(binaryOf(p).c_str(), GetFileExInfoStandard, &a)) return false;
  size = (uint64_t(a.nFileSizeHigh) << 32) | a.nFileSizeLow;
  mtime = (uint64_t(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
  return true;
}

std::string knownFolder(REFKNOWNFOLDERID id) {
  PWSTR p = nullptr;
  std::string out;
  if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) out = narrow(p);
  CoTaskMemFree(p);
  return out;
}

// VP.13a (review M2): whether a CLAP instrument follows CLAP_NOTE_EXPRESSION_TUNING, by ear. Key 69 is played for 16
// blocks of 512 frames at 48 kHz, plain and then with a +12 semitone tuning expression at its note-on; the rising zero
// crossings of the last 12 blocks (the attack left out) must be about twice as many (1.7 … 2.3) the second time. A
// plugin that ignores the expression (or makes no periodic sound) is left unverified: its default pitch out is MPE.
uint32_t risingCrossings(PluginInstance& p, bool tuned, int32_t noteId) {
  constexpr uint32_t kBlock = 512, kBlocks = 16, kSkip = 4;
  if (!p.activate(48000, kBlock).ok()) return 0;
  std::vector<float> l(kBlock), r(kBlock);
  float* out[2] = {l.data(), r.data()};
  uint32_t n = 0;
  float last = 0.0f;
  for (uint32_t b = 0; b < kBlocks; ++b) {
    PluginEvent ev[2];
    uint32_t ne = 0;
    if (b == 0) {
      ev[ne].kind = PluginEvent::Kind::NoteOn;
      ev[ne].key = 69;
      ev[ne].noteId = noteId;
      ev[ne++].value = 0.8;
      if (tuned) {
        ev[ne].kind = PluginEvent::Kind::NoteExpression;
        ev[ne].expr = NoteExpr::Tuning;
        ev[ne].key = 69;
        ev[ne].noteId = noteId;
        ev[ne++].value = 12.0;
      }
    }
    ProcessBlock pb;
    pb.frames = kBlock;
    pb.out = out;
    pb.outChannels = 2;
    pb.events = ev;
    pb.eventCount = ne;
    (void)p.process(pb);
    if (b < kSkip) {
      last = l[kBlock - 1];
      continue;
    }
    for (uint32_t f = 0; f < kBlock; ++f) {
      if (last <= 0.0f && l[f] > 0.0f) ++n;
      last = l[f];
    }
  }
  p.deactivate();
  return n;
}

bool hearsTuningExpression(PluginInstance& p) {
  const uint32_t plain = risingCrossings(p, false, 1);
  if (plain < 16) return false;  // no periodic sound to compare
  const double ratio = double(risingCrossings(p, true, 2)) / double(plain);
  return ratio >= 1.7 && ratio <= 2.3;
}

void describeInstance(PluginDescriptor& d) {
  auto inst = PluginInstance::create(d);
  if (!inst) throw std::runtime_error(inst.error().message);
  PluginInstance& p = **inst;
  p.describeInto(d);
  const uint32_t n = p.paramCount();
  d.params.clear();
  d.params.reserve(n);
  for (uint32_t i = 0; i < n; ++i)
    if (auto pi = p.paramInfo(i)) d.params.push_back(std::move(*pi));
  // VP.6b: whether it has an editor, never opening one: an editor created and destroyed with no message pumped in
  // between crashes LHI st1b / st4b (their GUI finishes initialising in a posted message; destroyed before it, it
  // dereferences null). Resizability is asked when the editor host opens it.
  d.hasEditor = p.hasEditor();
  if (p.activate(48000, 512).ok()) {
    d.latency = p.latency();
    d.tail = p.tail();
    p.deactivate();
  }
  // VP.13a (review M2): a VST3 that offers kTuningTypeID is taken at its word; a CLAP's note dialect only says it can
  // carry the expression, so it is heard (hearsTuningExpression).
  d.noteTuningVerified = d.format == PluginFormat::Vst3
                             ? d.noteExpressionTuning
                             : d.noteExpressionTuning && d.noteIn > 0 && d.mainOut > 0 && hearsTuningExpression(p);
}

LONG WINAPI exitOnCrash(EXCEPTION_POINTERS* e) {
  TerminateProcess(GetCurrentProcess(), e && e->ExceptionRecord ? e->ExceptionRecord->ExceptionCode : 3);
  return EXCEPTION_EXECUTE_HANDLER;
}

std::string quoteArg(const std::string& a) {
  std::string out = "\"";
  for (char c : a) {
    if (c == '"') out += '\\';
    out += c;
  }
  // A trailing backslash would escape the closing quote.
  size_t bs = 0;
  for (auto it = a.rbegin(); it != a.rend() && *it == '\\'; ++it) ++bs;
  out.append(bs, '\\');
  return out + "\"";
}

std::string readFile(const fs::path& p) {
  std::ifstream in(p, std::ios::binary);
  if (!in) return {};
  std::ostringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

const char* statusName(ScanStatus s) {
  return s == ScanStatus::Ok ? "ok" : s == ScanStatus::Failed ? "failed" : "timeout";
}

}  // namespace

// ---- child ----------------------------------------------------------------------------------------------------------

Result<std::vector<PluginDescriptor>> describeFile(const std::string& path) {
  const std::string ext = lowerExt(fs::path(widen(path)));
  std::vector<PluginDescriptor> out;
  try {
    if (ext == ".vst3") {
      auto classes = listVst3Classes(path);
      if (!classes) return std::move(classes).error();
      for (const auto& c : *classes) {
        PluginDescriptor d;
        d.format = PluginFormat::Vst3;
        d.uid = c.uid;
        d.name = c.name;
        d.vendor = c.vendor;
        d.version = c.version;
        d.path = path;
        d.category = c.subCategories.find("Instrument") != std::string::npos ? PluginCategory::Instrument
                                                                              : PluginCategory::Effect;
        describeInstance(d);
        out.push_back(std::move(d));
      }
    } else if (ext == ".clap") {
      auto classes = listClapClasses(path);
      if (!classes) return std::move(classes).error();
      for (const auto& c : *classes) {
        PluginDescriptor d;
        d.format = PluginFormat::Clap;
        d.uid = c.id;
        d.name = c.name;
        d.vendor = c.vendor;
        d.version = c.version;
        d.path = path;
        d.category = c.instrument ? PluginCategory::Instrument : PluginCategory::Effect;
        describeInstance(d);
        out.push_back(std::move(d));
      }
    } else {
      return Error{ErrorCode::Unsupported, "not a .vst3 or .clap file: " + path};
    }
  } catch (const std::exception& e) {
    return Error{ErrorCode::Device, e.what()};
  }
  if (out.empty()) return Error{ErrorCode::NotFound, "no plugin classes in " + path};
  return out;
}

int scanChildMain(const std::string& path, const std::string& outFile) {
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
  SetUnhandledExceptionFilter(exitOnCrash);
  json result;
  auto r = describeFile(path);
  if (r) {
    json plugins = json::array();
    for (const auto& d : *r) plugins.push_back(detail::toJsonValue(d));
    result = {{"ok", true}, {"plugins", std::move(plugins)}};
  } else {
    result = {{"ok", false}, {"error", r.error().message}};
  }
  std::ofstream out(fs::path(widen(outFile)), std::ios::binary | std::ios::trunc);
  out << result.dump();
  out.close();
  // Plugins unload with the process (no orderly unload: a bad deinit must not turn a good scan into a failure).
  std::fflush(nullptr);
  TerminateProcess(GetCurrentProcess(), r ? 0 : 1);
  return r ? 0 : 1;
}

// ---- parent ---------------------------------------------------------------------------------------------------------

std::string defaultCacheFile() {
  const std::string local = knownFolder(FOLDERID_LocalAppData);
  return local.empty() ? std::string() : local + "\\pqdaw\\plugins\\cache.json";
}

std::vector<std::string> defaultScanFolders() {
  std::vector<std::string> out;
  const std::string common = knownFolder(FOLDERID_ProgramFilesCommon);
  const std::string local = knownFolder(FOLDERID_LocalAppData);
  for (const std::string& f : {common.empty() ? std::string() : common + "\\VST3",
                               common.empty() ? std::string() : common + "\\CLAP",
                               local.empty() ? std::string() : local + "\\Programs\\Common\\CLAP"}) {
    std::error_code ec;
    if (!f.empty() && fs::is_directory(fs::path(widen(f)), ec)) out.push_back(f);
  }
  return out;
}

std::vector<std::string> findPluginFiles(const std::vector<std::string>& folders) {
  std::vector<std::string> out;
  for (const std::string& folder : folders) {
    std::error_code ec;
    fs::recursive_directory_iterator it(fs::path(widen(folder)), fs::directory_options::skip_permission_denied, ec), end;
    for (; !ec && it != end; it.increment(ec)) {
      const std::string ext = lowerExt(it->path());
      std::error_code e2;
      const bool dir = it->is_directory(e2);
      if (ext == ".vst3") {
        out.push_back(narrow(it->path().wstring()));
        if (dir) it.disable_recursion_pending();  // a bundle
      } else if (ext == ".clap" && !dir) {
        out.push_back(narrow(it->path().wstring()));
      }
    }
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  return out;
}

ScanEntry scanFileInChild(const std::string& childExe, const std::string& path, uint32_t timeoutMs) {
  ScanEntry e;
  e.path = path;
  statFile(fs::path(widen(path)), e.size, e.mtime);
  e.status = ScanStatus::Failed;

  wchar_t tmpDir[MAX_PATH + 1] = {};
  GetTempPathW(MAX_PATH, tmpDir);
  static std::atomic<uint32_t> counter{0};
  const fs::path outFile = fs::path(tmpDir) / (L"pqdaw-scan-" + std::to_wstring(GetCurrentProcessId()) + L"-" +
                                               std::to_wstring(counter.fetch_add(1)) + L".json");
  std::error_code ec;
  fs::remove(outFile, ec);

  std::wstring cmd = widen(quoteArg(childExe) + " --scan-plugin " + quoteArg(path) + " --out " +
                           quoteArg(narrow(outFile.wstring())));
  // stdio → NUL, the only handle the child inherits.
  SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
  HANDLE nul = CreateFileW(L"NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                           OPEN_EXISTING, 0, nullptr);
  SIZE_T attrSize = 0;
  InitializeProcThreadAttributeList(nullptr, 1, 0, &attrSize);
  std::vector<uint8_t> attrBuf(attrSize);
  auto* attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrBuf.data());
  InitializeProcThreadAttributeList(attrs, 1, 0, &attrSize);
  UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, &nul, sizeof(nul), nullptr, nullptr);
  STARTUPINFOEXW si{};
  si.StartupInfo.cb = sizeof(si);
  si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
  si.StartupInfo.hStdInput = si.StartupInfo.hStdOutput = si.StartupInfo.hStdError = nul;
  si.lpAttributeList = attrs;
  PROCESS_INFORMATION pi{};
  const BOOL started = CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, TRUE,
                                      CREATE_NO_WINDOW | CREATE_SUSPENDED | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                                      nullptr, &si.StartupInfo, &pi);
  DeleteProcThreadAttributeList(attrs);
  CloseHandle(nul);
  if (!started) {
    e.reason = "could not start the scanner (" + childExe + "), error " + std::to_string(GetLastError());
    return e;
  }
  // The child dies with us (job closed on our exit).
  HANDLE job = CreateJobObjectW(nullptr, nullptr);
  JOBOBJECT_EXTENDED_LIMIT_INFORMATION lim{};
  lim.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
  if (job) {
    SetInformationJobObject(job, JobObjectExtendedLimitInformation, &lim, sizeof(lim));
    AssignProcessToJobObject(job, pi.hProcess);
  }
  ResumeThread(pi.hThread);
  CloseHandle(pi.hThread);
  const DWORD w = WaitForSingleObject(pi.hProcess, timeoutMs);
  DWORD code = 0;
  if (w != WAIT_OBJECT_0) {
    TerminateProcess(pi.hProcess, 0xDEAD);
    WaitForSingleObject(pi.hProcess, 5000);
    e.status = ScanStatus::TimedOut;
    e.reason = "timed out after " + std::to_string(timeoutMs) + " ms";
  } else {
    GetExitCodeProcess(pi.hProcess, &code);
  }
  CloseHandle(pi.hProcess);
  if (job) CloseHandle(job);
  if (e.status == ScanStatus::TimedOut) {
    fs::remove(outFile, ec);
    return e;
  }
  const std::string text = readFile(outFile);
  fs::remove(outFile, ec);
  const json j = json::parse(text, nullptr, false);
  if ((code != 0 && code != 1) || j.is_discarded() || !j.is_object()) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "crashed (exit code 0x%08lX)", static_cast<unsigned long>(code));
    e.reason = buf;
    return e;
  }
  if (!j.value("ok", false)) {
    e.reason = j.value("error", std::string("failed to load"));
    return e;
  }
  for (const json& v : j["plugins"]) {
    PluginDescriptor d;
    if (detail::fromJsonValue(v, d)) e.plugins.push_back(std::move(d));
  }
  if (e.plugins.empty()) {
    e.reason = "no plugin classes";
    return e;
  }
  e.status = ScanStatus::Ok;
  return e;
}

std::vector<ScanEntry> loadCache(const std::string& file) {
  std::vector<ScanEntry> out;
  const json j = json::parse(readFile(fs::path(widen(file))), nullptr, false);
  // VP.13a: version 2 has the CLAP tuning verdict (noteTuningVerified): a version-1 cache is scanned again.
  if (j.is_discarded() || !j.is_object() || j.value("version", 0) != kCacheVersion) return out;
  const auto it = j.find("entries");
  if (it == j.end() || !it->is_array()) return out;
  for (const json& v : *it) {
    if (!v.is_object()) continue;
    ScanEntry e;
    e.path = v.value("path", "");
    e.size = v.value("size", uint64_t(0));
    e.mtime = v.value("mtime", uint64_t(0));
    const std::string st = v.value("status", "");
    e.status = st == "ok" ? ScanStatus::Ok : st == "timeout" ? ScanStatus::TimedOut : ScanStatus::Failed;
    e.reason = v.value("reason", "");
    if (auto p = v.find("plugins"); p != v.end() && p->is_array())
      for (const json& d : *p) {
        PluginDescriptor pd;
        if (detail::fromJsonValue(d, pd)) e.plugins.push_back(std::move(pd));
      }
    if (!e.path.empty()) out.push_back(std::move(e));
  }
  return out;
}

Status saveCache(const std::string& file, const std::vector<ScanEntry>& entries) {
  json a = json::array();
  for (const ScanEntry& e : entries) {
    json plugins = json::array();
    for (const auto& d : e.plugins) plugins.push_back(detail::toJsonValue(d));
    a.push_back({{"path", e.path}, {"size", e.size}, {"mtime", e.mtime}, {"status", statusName(e.status)},
                 {"reason", e.reason}, {"plugins", std::move(plugins)}});
  }
  const json root = {{"version", kCacheVersion}, {"entries", std::move(a)}};
  const fs::path p(widen(file));
  std::error_code ec;
  fs::create_directories(p.parent_path(), ec);
  const fs::path tmp = p.wstring() + L".tmp";
  {
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out) return Error{ErrorCode::Io, "cannot write " + file};
    out << root.dump();
    if (!out) return Error{ErrorCode::Io, "cannot write " + file};
  }
  if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
    return Error{ErrorCode::Io, "cannot replace " + file};
  return Ok{};
}

ScanResult scan(const ScanConfig& cfg, const std::function<void(uint32_t, uint32_t)>& progress) {
  ScanResult res;
  const std::vector<std::string> folders = cfg.folders.empty() ? defaultScanFolders() : cfg.folders;
  const std::string cacheFile = cfg.cacheFile.empty() ? defaultCacheFile() : cfg.cacheFile;
  const std::vector<std::string> files = findPluginFiles(folders);
  std::map<std::string, ScanEntry> cached;
  if (!cacheFile.empty())
    for (auto& e : loadCache(cacheFile)) cached[e.path] = std::move(e);

  res.entries.resize(files.size());
  std::vector<size_t> todo;
  for (size_t i = 0; i < files.size(); ++i) {
    uint64_t size = 0, mtime = 0;
    statFile(fs::path(widen(files[i])), size, mtime);
    auto it = cached.find(files[i]);
    const bool retry = std::find(cfg.retry.begin(), cfg.retry.end(), files[i]) != cfg.retry.end();  // VP.7
    if (it != cached.end() && !retry && it->second.size == size && it->second.mtime == mtime &&
        (it->second.status == ScanStatus::Ok || !cfg.rescanFailed)) {
      res.entries[i] = std::move(it->second);
    } else {
      todo.push_back(i);
    }
  }
  res.stats.files = uint32_t(files.size());
  res.stats.childrenLaunched = uint32_t(todo.size());
  const uint32_t total = uint32_t(files.size());
  std::atomic<uint32_t> done{total - uint32_t(todo.size())};
  if (progress) progress(done.load(), total);

  std::atomic<size_t> next{0};
  std::mutex progressMutex;
  const auto worker = [&] {
    for (size_t k; (k = next.fetch_add(1)) < todo.size();) {
      const size_t i = todo[k];
      res.entries[i] = scanFileInChild(cfg.childExe, files[i], cfg.timeoutMs);
      const uint32_t d = done.fetch_add(1) + 1;
      if (progress) {
        std::lock_guard lock(progressMutex);
        progress(d, total);
      }
    }
  };
  const uint32_t nThreads = std::min<uint32_t>(std::max(1u, cfg.maxParallel), uint32_t(todo.size()));
  std::vector<std::thread> threads;
  for (uint32_t t = 1; t < nThreads; ++t) threads.emplace_back(worker);
  if (nThreads > 0) worker();
  for (auto& t : threads) t.join();

  // VP.6: the user's window-editor flags survive a file's rescan.
  for (const size_t i : todo)
    if (auto it = cached.find(files[i]); it != cached.end())
      for (PluginDescriptor& d : res.entries[i].plugins)
        for (const PluginDescriptor& old : it->second.plugins)
          if (old.windowEditor && old.key() == d.key()) d.windowEditor = true;
  for (const auto& e : res.entries)
    if (e.status != ScanStatus::Ok) ++res.stats.failed;
  if (!cacheFile.empty())
    if (Status s = saveCache(cacheFile, res.entries); !s) res.cacheError = s.error().message;
  return res;
}

Status setWindowEditor(const std::string& cacheFile, const std::string& key, bool on) {
  const std::string file = cacheFile.empty() ? defaultCacheFile() : cacheFile;
  std::vector<ScanEntry> entries = loadCache(file);
  bool found = false;
  for (ScanEntry& e : entries)
    for (PluginDescriptor& d : e.plugins)
      if (d.key() == key) {
        d.windowEditor = on;
        found = true;
      }
  if (!found) return Error{ErrorCode::NotFound, "plugin " + key + " is not in the scan cache"};
  return saveCache(file, entries);
}

bool windowEditorFlag(const std::string& cacheFile, const std::string& key) {
  for (const ScanEntry& e : loadCache(cacheFile.empty() ? defaultCacheFile() : cacheFile))
    for (const PluginDescriptor& d : e.plugins)
      if (d.key() == key) return d.windowEditor;
  return false;
}

ScanService::~ScanService() {
  if (thread_.joinable()) thread_.join();
}

bool ScanService::start(ScanConfig cfg, std::function<void()> finished) {
  if (running()) return false;
  if (thread_.joinable()) thread_.join();
  running_.store(true, std::memory_order_release);
  done_.store(0);
  total_.store(0);
  thread_ = std::thread([this, cfg = std::move(cfg), finished = std::move(finished)] {
    ScanResult r = scan(cfg, [this](uint32_t d, uint32_t t) {
      done_.store(d, std::memory_order_relaxed);
      total_.store(t, std::memory_order_relaxed);
    });
    {
      std::lock_guard lock(mutex_);
      result_ = std::move(r);
    }
    running_.store(false, std::memory_order_release);
    if (finished) finished();
  });
  return true;
}

void ScanService::wait() {
  if (thread_.joinable()) thread_.join();
}

ScanResult ScanService::result() const {
  std::lock_guard lock(mutex_);
  return result_;
}

}  // namespace pq::plugins
