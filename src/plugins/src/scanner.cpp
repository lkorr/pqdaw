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
#include <utility>

#include <nlohmann/json.hpp>

#include "clap_instance.h"
#include "descriptor_json.h"
#include "pq/core/file_io.h"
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

constexpr int kCacheVersion = 3;  // VP.13a: + noteTuningVerified; OPT I1: without the MIDI proxies among the params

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

// PB.1: a .vst3 folder whose binary is not where a bundle's is but that holds a nested .vst3 bundle (dearVR MICRO:
// X.vst3\X.vst3\Contents\x86_64-win\X.vst3): findPluginFiles enters it and lists the inner bundle.
bool wrapsNestedBundle(const fs::path& dir) {
  std::error_code ec;
  if (fs::exists(binaryOf(dir), ec)) return false;
  for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::error_code e2;
    if (it->is_directory(e2) && lowerExt(it->path()) == ".vst3") return true;
  }
  return false;
}

// PB.1: what the binary is, from its header, before any child is started: a Windows x64 PE goes on to a child; other
// builds are Skipped and a bundle without its binary Failed, with the reason in plain words. True when `e` is decided.
bool checkBinary(const fs::path& p, ScanEntry& e) {
  const auto decide = [&](ScanStatus s, std::string why) {
    e.status = s;
    e.reason = std::move(why);
    return true;
  };
  std::error_code ec;
  const fs::path bin = binaryOf(p);
  if (fs::is_directory(p, ec) && !fs::is_regular_file(bin, ec)) {
    // A bundle without Contents\x86_64-win\<name>.vst3: built for another platform, or broken.
    const fs::path contents = p / L"Contents";
    bool win64 = false, win32 = false, arm = false, lin = false, mac = false;
    for (fs::directory_iterator it(contents, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
      std::string n = narrow(it->path().filename().wstring());
      std::transform(n.begin(), n.end(), n.begin(), [](unsigned char c) { return char(std::tolower(c)); });
      if (n == "x86_64-win") win64 = true;
      else if (n == "x86-win") win32 = true;
      else if (n.ends_with("-win")) arm = true;  // arm64-win, arm64ec-win, arm64x-win, arm-win
      else if (n.ends_with("-linux")) lin = true;
      else if (n == "macos") mac = true;
    }
    const std::string want = "Contents\\x86_64-win\\" + narrow(p.filename().wstring());
    if (win64) {
      std::error_code e2;
      return decide(ScanStatus::Failed, fs::is_empty(contents / L"x86_64-win", e2)
                                            ? "empty bundle: nothing in Contents\\x86_64-win (a broken install)"
                                            : "missing DLL: the bundle has no " + want);
    }
    if (win32) return decide(ScanStatus::Skipped, "32-bit build");
    if (arm) return decide(ScanStatus::Skipped, "ARM build");
    if (lin) return decide(ScanStatus::Skipped, "not a Windows build (Linux)");
    if (mac) return decide(ScanStatus::Skipped, "not a Windows build (macOS)");
    return decide(ScanStatus::Failed, "empty bundle: no " + want + " (a broken install)");
  }
  std::ifstream in(bin, std::ios::binary);
  unsigned char h[64] = {};
  if (!in || !in.read(reinterpret_cast<char*>(h), sizeof h))
    return decide(ScanStatus::Failed, in ? "not a plugin: the file is too short" : "cannot read the file");
  const auto u32le = [](const unsigned char* b) { return uint32_t(b[0]) | uint32_t(b[1]) << 8 | uint32_t(b[2]) << 16 |
                                                         uint32_t(b[3]) << 24; };
  if (h[0] == 0x7F && h[1] == 'E' && h[2] == 'L' && h[3] == 'F')
    return decide(ScanStatus::Skipped, "not a Windows build (Linux)");
  const uint32_t magic = u32le(h);
  if (magic == 0xFEEDFACEu || magic == 0xFEEDFACFu || magic == 0xCEFAEDFEu || magic == 0xCFFAEDFEu ||
      magic == 0xBEBAFECAu)
    return decide(ScanStatus::Skipped, "not a Windows build (macOS)");
  if (h[0] != 'M' || h[1] != 'Z') return decide(ScanStatus::Skipped, "not a Windows build");
  unsigned char pe[6] = {};
  in.seekg(std::streamoff(u32le(h + 0x3C)));
  if (!in.read(reinterpret_cast<char*>(pe), sizeof pe) || pe[0] != 'P' || pe[1] != 'E' || pe[2] != 0 || pe[3] != 0)
    return decide(ScanStatus::Skipped, "not a Windows build");
  switch (uint16_t(pe[4] | pe[5] << 8)) {  // IMAGE_FILE_HEADER::Machine
    case IMAGE_FILE_MACHINE_AMD64: return false;  // the one we load
    case IMAGE_FILE_MACHINE_I386: return decide(ScanStatus::Skipped, "32-bit build");
    case IMAGE_FILE_MACHINE_ARM64:
    case IMAGE_FILE_MACHINE_ARMNT: return decide(ScanStatus::Skipped, "ARM build");
    default: return decide(ScanStatus::Skipped, "not an x64 Windows build");
  }
}

// PB.1: a plain reason for a LoadLibrary failure (the binary itself was found and is an x64 PE).
std::string loadErrorReason(DWORD err) {
  switch (err) {
    case ERROR_MOD_NOT_FOUND: return "missing DLL: a library it needs is not installed";
    case ERROR_PROC_NOT_FOUND: return "missing DLL function: a library it needs is the wrong version";
    case ERROR_BAD_EXE_FORMAT: return "cannot load: not a 64-bit Windows DLL";
    case ERROR_DLL_INIT_FAILED: return "cannot load: its DLL failed to initialise";
    case ERROR_ACCESS_DENIED: return "cannot load: access denied";
    default: return "cannot load: Windows error " + std::to_string(err);
  }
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
  // OPT I1: without the params that only stand for a MIDI controller. A JUCE VST3 has 16 channels x 130 of them ("MIDI CC
  // 3|74"): they were three quarters of all params in the cache, the menus' lists and the songs. What the user may expose
  // or automate says so itself (kCanAutomate), and the instance finds the bend's and the controllers' again on its own.
  const std::vector<uint32_t> midi = p.midiParams();
  d.params.clear();
  for (uint32_t i = 0; i < n; ++i)
    if (auto pi = p.paramInfo(i);
        pi && ((pi->flags & ParamInfo::Automatable) != 0 || !std::binary_search(midi.begin(), midi.end(), pi->id)))
      d.params.push_back(std::move(*pi));
  d.params.shrink_to_fit();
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
  switch (s) {
    case ScanStatus::Ok: return "ok";
    case ScanStatus::Failed: return "failed";
    case ScanStatus::TimedOut: return "timeout";
    case ScanStatus::Skipped: return "skipped";
  }
  return "failed";
}

}  // namespace

// ---- child ----------------------------------------------------------------------------------------------------------

Result<std::vector<PluginDescriptor>> describeFile(const std::string& path) {
  const fs::path fsPath(widen(path));
  const std::string ext = lowerExt(fsPath);
  if (ext != ".vst3" && ext != ".clap") return Error{ErrorCode::Unsupported, "not a .vst3 or .clap file: " + path};
  // PB.1: load the binary here first, so a failure says why in plain words (the SDK / CLAP loader then take their own
  // reference to the same module; ours is dropped at the end).
  const fs::path bin = binaryOf(fsPath);
  std::error_code ec;
  if (!fs::is_regular_file(bin, ec))
    return Error{ErrorCode::NotFound,
                 "empty bundle: no Contents\\x86_64-win\\" + narrow(fsPath.filename().wstring())};
  if (Status ole = detail::enterPluginApartment(); !ole) return std::move(ole).error();  // before its DllMain runs
  HMODULE pre = LoadLibraryW(bin.c_str());
  if (!pre) return Error{ErrorCode::Io, loadErrorReason(GetLastError())};
  struct Unload {
    HMODULE m;
    ~Unload() { FreeLibrary(m); }
  } unload{pre};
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
    } else {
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
    }
  } catch (const std::exception& e) {
    return Error{ErrorCode::Device, e.what()};
  }
  if (out.empty()) return Error{ErrorCode::NotFound, "no plugins inside (the file loads but lists none)"};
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
  out << result.dump(-1, ' ', false, json::error_handler_t::replace);  // AU.2: a non-UTF-8 name must not throw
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
        if (dir && wrapsNestedBundle(it->path())) continue;  // PB.1: the inner bundle is listed instead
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

ScanEntry scanFileInChild(const std::string& childExe, const std::string& path, uint32_t timeoutMs,
                          const std::atomic<bool>* cancel) {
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
  // AU.2: waited in slices so a cancel (the app quitting) ends it within ~50 ms instead of at the timeout.
  constexpr DWORD kSliceMs = 50;
  DWORD w = WAIT_TIMEOUT;
  bool cancelled = false;
  for (DWORD waited = 0; waited < timeoutMs;) {
    const DWORD slice = cancel != nullptr ? std::min(kSliceMs, timeoutMs - waited) : timeoutMs;
    w = WaitForSingleObject(pi.hProcess, slice);
    if (w != WAIT_TIMEOUT) break;
    waited += slice;
    if (cancel != nullptr && cancel->load(std::memory_order_acquire)) {
      cancelled = true;
      break;
    }
  }
  DWORD code = 0;
  if (w != WAIT_OBJECT_0) {
    TerminateProcess(pi.hProcess, 0xDEAD);
    WaitForSingleObject(pi.hProcess, 5000);
    if (cancelled) {
      e.reason = "scan cancelled";
    } else {
      e.status = ScanStatus::TimedOut;
      char buf[64];
      std::snprintf(buf, sizeof buf, "timed out while scanning (no answer in %.1f s)", timeoutMs / 1000.0);
      e.reason = buf;
    }
  } else {
    GetExitCodeProcess(pi.hProcess, &code);
  }
  CloseHandle(pi.hProcess);
  if (job) CloseHandle(job);
  if (e.status == ScanStatus::TimedOut || cancelled) {
    fs::remove(outFile, ec);
    return e;
  }
  const std::string text = readFile(outFile);
  fs::remove(outFile, ec);
  const json j = json::parse(text, nullptr, false);
  if ((code != 0 && code != 1) || j.is_discarded() || !j.is_object()) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "crashed while scanning (exit code 0x%08lX)", static_cast<unsigned long>(code));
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
    e.reason = "no plugins inside (the file loads but lists none)";
    return e;
  }
  e.status = ScanStatus::Ok;
  return e;
}

std::vector<ScanEntry> loadCache(const std::string& file) {
  std::vector<ScanEntry> out;
  const json j = json::parse(readFile(fs::path(widen(file))), nullptr, false);
  // A cache of another version is scanned again (kCacheVersion: what each one changed).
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
    e.status = st == "ok"        ? ScanStatus::Ok
               : st == "timeout" ? ScanStatus::TimedOut
               : st == "skipped" ? ScanStatus::Skipped
                                 : ScanStatus::Failed;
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

namespace {

// B7 (AU.2): the scan's write and setWindowEditor's read-modify-write of the cache (the app's flag writer thread and the
// scan thread can both reach them) one at a time.
std::mutex& cacheWriteMutex() {
  static std::mutex m;  // lint-static-ok: the cache file's writers (off the audio thread)
  return m;
}

Status saveCacheLocked(const std::string& file, const std::vector<ScanEntry>& entries) {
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
  const std::string text = root.dump(-1, ' ', false, json::error_handler_t::replace);  // AU.2: never throws on a name
  if (Status w = writeFileAtomic(p, text.data(), text.size()); !w) return Error{ErrorCode::Io, w.error().message};
  return Ok{};
}

}  // namespace

Status saveCache(const std::string& file, const std::vector<ScanEntry>& entries) {
  std::lock_guard lock(cacheWriteMutex());
  return saveCacheLocked(file, entries);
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
  size_t asCached = 0;  // AQ.21: files whose entry is the cache's
  for (size_t i = 0; i < files.size(); ++i) {
    const fs::path p(widen(files[i]));
    uint64_t size = 0, mtime = 0;
    statFile(p, size, mtime);
    auto it = cached.find(files[i]);
    const bool retry = std::find(cfg.retry.begin(), cfg.retry.end(), files[i]) != cfg.retry.end();  // VP.7
    const bool same = it != cached.end() && !retry && it->second.size == size && it->second.mtime == mtime;
    if (same && it->second.status == ScanStatus::Ok) {
      res.entries[i] = std::move(it->second);
      ++asCached;
      continue;
    }
    // PB.1: anything not cached as ok has its header read first (cheap): a build we don't load never reaches a child,
    // and a file cached as failed before this check (a Linux build) is skipped now.
    ScanEntry& e = res.entries[i];
    e.path = files[i];
    e.size = size;
    e.mtime = mtime;
    if (checkBinary(p, e)) {
      asCached += same && it->second.status == e.status && it->second.reason == e.reason ? 1u : 0u;
      continue;
    }
    if (same && !cfg.rescanFailed) {
      e = std::move(it->second);
      ++asCached;
    } else {
      todo.push_back(i);
    }
  }
  // AQ.21: with every file as cached and no cached file gone the cache says it already: not written again (12 MB for some
  // 140 plugins, at every start).
  std::error_code cacheEc;
  const bool cacheHolds = asCached == files.size() && cached.size() == files.size() && fs::exists(fs::path(widen(cacheFile)), cacheEc);
  res.stats.files = uint32_t(files.size());
  res.stats.childrenLaunched = uint32_t(todo.size());
  const uint32_t total = uint32_t(files.size());
  std::atomic<uint32_t> done{total - uint32_t(todo.size())};
  if (progress) progress(done.load(), total);

  std::atomic<size_t> next{0};
  std::mutex progressMutex;
  auto cancelled = [&] { return cfg.cancel != nullptr && cfg.cancel->load(std::memory_order_acquire); };
  std::vector<uint8_t> finished(todo.size(), 0);  // AU.2: per todo file, scanned to its end (not cancelled)
  const auto worker = [&] {
    for (size_t k; !cancelled() && (k = next.fetch_add(1)) < todo.size();) {
      const size_t i = todo[k];
      res.entries[i] = scanFileInChild(cfg.childExe, files[i], cfg.timeoutMs, cfg.cancel);
      if (cancelled()) break;  // (its child may have been terminated: scanned again at the next start)
      finished[k] = 1;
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
  for (size_t k = 0; k < todo.size(); ++k)
    if (auto it = cached.find(files[todo[k]]); finished[k] != 0 && it != cached.end())
      for (PluginDescriptor& d : res.entries[todo[k]].plugins)
        for (const PluginDescriptor& old : it->second.plugins)
          if (old.windowEditor && old.key() == d.key()) d.windowEditor = true;
  // AU.2: a cancelled scan's unfinished files keep their cached entry (none: they are left out), so the cache never
  // records a file as failed because the app quit while it was scanned.
  if (cancelled()) {
    std::vector<uint8_t> drop(res.entries.size(), 0);
    for (size_t k = 0; k < todo.size(); ++k)
      if (finished[k] == 0) {
        if (auto it = cached.find(files[todo[k]]); it != cached.end()) res.entries[todo[k]] = std::move(it->second);
        else drop[todo[k]] = 1;
      }
    size_t n = 0;
    for (size_t i = 0; i < res.entries.size(); ++i)
      if (drop[i] == 0) res.entries[n++] = std::move(res.entries[i]);
    res.entries.resize(n);
  }
  for (const auto& e : res.entries) {
    if (e.status == ScanStatus::Skipped) ++res.stats.skipped;
    else if (e.status != ScanStatus::Ok) ++res.stats.failed;
  }
  if (!cacheFile.empty() && !cacheHolds)
    if (Status s = saveCache(cacheFile, res.entries); !s) res.cacheError = s.error().message;
  return res;
}

Status setWindowEditor(const std::string& cacheFile, const std::string& key, bool on) {
  const std::string file = cacheFile.empty() ? defaultCacheFile() : cacheFile;
  std::lock_guard lock(cacheWriteMutex());
  std::vector<ScanEntry> entries = loadCache(file);
  bool found = false;
  for (ScanEntry& e : entries)
    for (PluginDescriptor& d : e.plugins)
      if (d.key() == key) {
        d.windowEditor = on;
        found = true;
      }
  if (!found) return Error{ErrorCode::NotFound, "plugin " + key + " is not in the scan cache"};
  return saveCacheLocked(file, entries);
}

bool windowEditorFlag(const std::string& cacheFile, const std::string& key) {
  for (const ScanEntry& e : loadCache(cacheFile.empty() ? defaultCacheFile() : cacheFile))
    for (const PluginDescriptor& d : e.plugins)
      if (d.key() == key) return d.windowEditor;
  return false;
}

ScanService::~ScanService() {
  cancel();
  if (thread_.joinable()) thread_.join();
}

bool ScanService::start(ScanConfig cfg, std::function<void()> finished) {
  if (running()) return false;
  if (thread_.joinable()) thread_.join();
  cancel_.store(false, std::memory_order_release);
  cfg.cancel = &cancel_;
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

ScanResult ScanService::takeResult() {
  std::lock_guard lock(mutex_);
  return std::exchange(result_, {});
}

}  // namespace pq::plugins
