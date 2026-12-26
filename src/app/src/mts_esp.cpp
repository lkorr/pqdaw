// VP.11: the MTS-ESP master (pq/app/mts_esp.h). The export names and signatures are those of the MTS-ESP SDK's
// Master/libMTSMaster.cpp (Copyright (C) 2021 by ODDSound Ltd., 0BSD), commit f214739b8832e7f297cb9970d0c0efbf783f1462.
#include "pq/app/mts_esp.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <cstring>
#include <filesystem>

namespace pq::app {

namespace {

std::string utf8(const std::wstring& w) {
  if (w.empty()) return {};
  const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
  std::string s(static_cast<size_t>(n), '\0');
  WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), s.data(), n, nullptr, nullptr);
  return s;
}

}  // namespace

std::wstring defaultLibMtsPath() {
  PWSTR folder = nullptr;
  std::wstring path;
  if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_ProgramFilesCommon, 0, nullptr, &folder)) && folder != nullptr)
    path = std::wstring(folder) + L"\\MTS-ESP\\LIBMTS.dll";
  CoTaskMemFree(folder);
  return path;
}

struct MtsEspMaster::Api {
  HMODULE module = nullptr;
  void (*RegisterMaster)(void*) = nullptr;
  void (*DeregisterMaster)() = nullptr;
  void (*Reinitialize)() = nullptr;
  bool (*HasMaster)() = nullptr;
  bool (*HasIPC)() = nullptr;
  int (*GetNumClients)() = nullptr;
  void (*SetNoteTunings)(const double*) = nullptr;
  void (*SetScaleName)(const char*) = nullptr;
  void (*FilterNote)(bool, char, signed char) = nullptr;
  void (*ClearNoteFilter)() = nullptr;
  void (*SetMultiChannel)(bool, signed char) = nullptr;
  void (*SetMultiChannelNoteTunings)(const double*, signed char) = nullptr;
  void (*FilterNoteMultiChannel)(bool, char, signed char) = nullptr;
  void (*ClearNoteFilterMultiChannel)(signed char) = nullptr;
  ~Api() {
    if (module != nullptr) FreeLibrary(module);
  }
};

MtsEspMaster::MtsEspMaster(std::wstring libraryPath) : path_(std::move(libraryPath)) {}

MtsEspMaster::~MtsEspMaster() { disable(); }

bool MtsEspMaster::load() {
  if (tried_) return api_ != nullptr;
  tried_ = true;
  if (path_.empty()) {
    loadError_ = "MTS-ESP is not installed (the Common Files folder is unknown)";
    return false;
  }
  std::error_code ec;
  if (!std::filesystem::exists(std::filesystem::path(path_), ec)) {
    loadError_ = "MTS-ESP is not installed (no " + utf8(path_) + ")";
    return false;
  }
  auto api = std::make_unique<Api>();
  api->module = LoadLibraryW(path_.c_str());
  if (api->module == nullptr) {
    loadError_ = "LIBMTS.dll did not load (" + utf8(path_) + ", error " + std::to_string(GetLastError()) + ")";
    return false;
  }
  auto get = [&](auto& fn, const char* name) {
    fn = reinterpret_cast<std::remove_reference_t<decltype(fn)>>(reinterpret_cast<void*>(GetProcAddress(api->module, name)));
  };
  get(api->RegisterMaster, "MTS_RegisterMaster");
  get(api->DeregisterMaster, "MTS_DeregisterMaster");
  get(api->Reinitialize, "MTS_Reinitialize");
  get(api->HasMaster, "MTS_HasMaster");
  get(api->HasIPC, "MTS_HasIPC");
  get(api->GetNumClients, "MTS_GetNumClients");
  get(api->SetNoteTunings, "MTS_SetNoteTunings");
  get(api->SetScaleName, "MTS_SetScaleName");
  get(api->FilterNote, "MTS_FilterNote");
  get(api->ClearNoteFilter, "MTS_ClearNoteFilter");
  get(api->SetMultiChannel, "MTS_SetMultiChannel");
  get(api->SetMultiChannelNoteTunings, "MTS_SetMultiChannelNoteTunings");
  get(api->FilterNoteMultiChannel, "MTS_FilterNoteMultiChannel");
  get(api->ClearNoteFilterMultiChannel, "MTS_ClearNoteFilterMultiChannel");
  if (api->RegisterMaster == nullptr || api->DeregisterMaster == nullptr || api->SetNoteTunings == nullptr) {
    loadError_ = "LIBMTS.dll has no master interface (" + utf8(path_) + ")";
    return false;
  }
  api_ = std::move(api);
  return true;
}

MtsEspMaster::Status MtsEspMaster::status() {
  Status s;
  s.available = load();
  if (!s.available) {
    s.message = loadError_;
    return s;
  }
  s.registered = registered_;
  s.canReinitialise = !registered_ && canReinit_;
  if (registered_) s.clients = api_->GetNumClients != nullptr ? api_->GetNumClients() : 0;
  else s.message = refusal_;
  return s;
}

MtsEspMaster::Status MtsEspMaster::enable(std::shared_ptr<const engine::MtsOutput> out) {
  if (!load()) return status();
  if (registered_) return status();
  // The SDK's MTS_CanRegisterMaster: no master registered (a library without the query: assume none).
  if (api_->HasMaster != nullptr && api_->HasMaster()) {
    canReinit_ = api_->HasIPC != nullptr && api_->HasIPC();
    refusal_ = canReinit_ ? "Another MTS-ESP master is active (another host or plugin). If it crashed, Reinitialise."
                          : "Another MTS-ESP master is active (another host or plugin): close it first.";
    return status();
  }
  // VP.13a (review L15): the push thread's stop event first; without it the thread could not be stopped.
  stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (stopEvent_ == nullptr) {
    refusal_ = "MTS-ESP: could not create the push thread's event (error " + std::to_string(GetLastError()) + ")";
    canReinit_ = false;
    return status();
  }
  refusal_.clear();
  canReinit_ = false;
  api_->RegisterMaster(nullptr);
  registered_ = true;
  out_ = std::move(out);
  pushed_.store(0, std::memory_order_release);
  thread_ = std::thread([this] { run(); });
  return status();
}

MtsEspMaster::Status MtsEspMaster::reinitialise(std::shared_ptr<const engine::MtsOutput> out) {
  if (!load() || registered_) return status();
  if (api_->Reinitialize != nullptr) api_->Reinitialize();
  return enable(std::move(out));
}

void MtsEspMaster::setOutput(std::shared_ptr<const engine::MtsOutput> out) {  // TB.5
  if (!registered_ || out == out_) return;
  SetEvent(static_cast<HANDLE>(stopEvent_));
  if (thread_.joinable()) thread_.join();
  ResetEvent(static_cast<HANDLE>(stopEvent_));
  out_ = std::move(out);
  pushed_.store(0, std::memory_order_release);
  thread_ = std::thread([this] { run(); });
}

void MtsEspMaster::disable() {
  if (thread_.joinable()) {
    SetEvent(static_cast<HANDLE>(stopEvent_));
    thread_.join();
  }
  if (stopEvent_ != nullptr) {
    CloseHandle(static_cast<HANDLE>(stopEvent_));
    stopEvent_ = nullptr;
  }
  if (registered_ && api_) api_->DeregisterMaster();  // (the thread left its multi-channel tables)
  registered_ = false;
  out_.reset();
}

void MtsEspMaster::setScaleName(std::string name) {
  std::lock_guard lock(nameMutex_);
  if (name == scaleName_) return;
  scaleName_ = std::move(name);
  ++nameSerial_;
}

void MtsEspMaster::run() {  // the push thread
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
  SetThreadDescription(GetCurrentThread(), L"pqdaw MTS-ESP");
  HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  if (timer == nullptr) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);  // older Windows: ~1 tick resolution
  const HANDLE stop = static_cast<HANDLE>(stopEvent_);
  const HANDLE waits[2] = {stop, timer};
  // VP.13a (review L15): 1 ms while the tables move (within 100 ms of the last change), 5 ms when nothing changes
  // (the thread no longer wakes 1000 times a second for nothing); no timer: the stop event's own timeout.
  // OPT I8: 50 ms while no plugin listens. Not with one: the first change after a rest would reach it that late, heard.
  auto wait = [&](DWORD ms) -> bool {  // false: stop (or a failed wait: stopping is the safe answer)
    if (timer != nullptr) {
      LARGE_INTEGER due;
      due.QuadPart = -10000LL * ms;
      if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE))
        return WaitForMultipleObjects(2, waits, FALSE, INFINITE) == WAIT_OBJECT_0 + 1;
    }
    return WaitForSingleObject(stop, ms) == WAIT_TIMEOUT;
  };
  ULONGLONG lastChange = GetTickCount64();
  const Api& api = *api_;
  uint64_t versions[engine::kMtsTables] = {};
  bool used[engine::kMtsTables] = {};
  uint64_t mapped[engine::kMtsTables][2] = {};
  bool first = true;
  uint64_t seenChanges = 0, seenName = 0;
  engine::MtsOutput::Table t;
  for (;;) {
    {
      std::string name;
      bool sendName = false;
      {
        std::lock_guard lock(nameMutex_);
        if (nameSerial_ != seenName) {
          seenName = nameSerial_;
          name = scaleName_;
          sendName = true;
        }
      }
      if (sendName && api.SetScaleName != nullptr) api.SetScaleName(name.c_str());
    }
    const uint64_t changes = out_->changes();
    if (first || changes != seenChanges) {
      for (uint32_t k = 0; k < engine::kMtsTables; ++k) {
        out_->read(k, t);
        if (!first && t.version == versions[k]) continue;
        versions[k] = t.version;
        const auto ch = static_cast<signed char>(k);
        const bool mapChanged = first || t.mapped[0] != mapped[k][0] || t.mapped[1] != mapped[k][1] || t.used != used[k];
        if (k == 0) {
          if (t.used) api.SetNoteTunings(t.hz);
          if (mapChanged && api.ClearNoteFilter != nullptr && api.FilterNote != nullptr) {
            api.ClearNoteFilter();
            if (t.used)
              for (uint32_t key = 0; key < engine::kMtsKeys; ++key)
                if (!t.isMapped(key)) api.FilterNote(true, static_cast<char>(key), -1);
          }
        } else if (t.used) {
          if (api.SetMultiChannel != nullptr && !used[k]) api.SetMultiChannel(true, ch);
          if (api.SetMultiChannelNoteTunings != nullptr) api.SetMultiChannelNoteTunings(t.hz, ch);
          if (mapChanged && api.ClearNoteFilterMultiChannel != nullptr && api.FilterNoteMultiChannel != nullptr) {
            api.ClearNoteFilterMultiChannel(ch);
            for (uint32_t key = 0; key < engine::kMtsKeys; ++key)
              if (!t.isMapped(key)) api.FilterNoteMultiChannel(true, static_cast<char>(key), ch);
          }
        } else if (used[k] && api.SetMultiChannel != nullptr) {
          api.SetMultiChannel(false, ch);
        }
        used[k] = t.used;
        mapped[k][0] = t.mapped[0];
        mapped[k][1] = t.mapped[1];
      }
      first = false;
      seenChanges = changes;
      pushed_.store(changes, std::memory_order_release);
      lastChange = GetTickCount64();
    }
    const bool moving = GetTickCount64() - lastChange < 100;
    const bool heard = moving || api.GetNumClients == nullptr || api.GetNumClients() > 0;
    if (!wait(moving ? 1u : heard ? 5u : 50u)) break;
  }
  for (uint32_t k = 1; k < engine::kMtsTables; ++k)  // leave the multi-channel system
    if (used[k] && api.SetMultiChannel != nullptr) api.SetMultiChannel(false, static_cast<signed char>(k));
  if (timer != nullptr) {
    CancelWaitableTimer(timer);
    CloseHandle(timer);
  }
}

}  // namespace pq::app
