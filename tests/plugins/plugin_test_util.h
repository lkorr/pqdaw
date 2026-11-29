#pragma once

#include <windows.h>

#include <filesystem>
#include <string>
#include <vector>

#include "pq/plugins/descriptor.h"
#include "pq/plugins/scanner.h"
#include "pq_test_plugin_api.h"

namespace pqt {

namespace fs = std::filesystem;

inline std::string pluginsDir() { return PQ_TEST_PLUGINS_DIR; }
inline std::string scanExe() { return PQ_PLUGIN_SCAN_EXE; }
inline std::string synthPath(pq::plugins::PluginFormat f) {
  return pluginsDir() + (f == pq::plugins::PluginFormat::Vst3 ? "/pq_test_synth.vst3" : "/pq_test_synth.clap");
}
inline std::string fxPath(pq::plugins::PluginFormat f) {
  return pluginsDir() + (f == pq::plugins::PluginFormat::Vst3 ? "/pq_test_fx.vst3" : "/pq_test_fx.clap");
}
// The DLL a plugin path loads (a bundle's inner binary).
inline fs::path binaryPath(const std::string& p) {
  fs::path path(p);
  if (fs::is_directory(path)) return path / "Contents" / "x86_64-win" / path.filename();
  return path;
}

// Describes a known-good test plugin in this process (the scanner child's function).
inline pq::plugins::PluginDescriptor describeOne(const std::string& path) {
  auto r = pq::plugins::describeFile(path);
  if (!r || r->empty()) return {};
  return r->front();
}

// The loaded test plugin's log functions (the file must be loaded, i.e. an instance exists).
template <class Fn>
Fn pluginFn(const std::string& path, const char* name) {
  HMODULE m = GetModuleHandleW(binaryPath(path).wstring().c_str());
  return m ? reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(m, name))) : nullptr;
}

inline std::vector<PqTestLogEntry> drainLog(const std::string& path) {
  std::vector<PqTestLogEntry> out;
  auto fn = pluginFn<PqTestLogFn>(path, "pq_test_plugin_log");
  if (!fn) return out;
  PqTestLogEntry buf[256];
  for (uint32_t n; (n = fn(buf, 256)) > 0;) out.insert(out.end(), buf, buf + n);
  return out;
}

// A fresh temporary directory, removed on destruction.
struct TempDir {
  fs::path path;
  explicit TempDir(const char* tag) {
    path = fs::temp_directory_path() / (std::string("pq_tests_plugins_") + tag + "_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(path, ec);
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  std::string str() const { return path.string(); }
};

}  // namespace pqt
