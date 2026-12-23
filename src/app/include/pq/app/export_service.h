#pragma once

// The app's Export Audio job (EX.2): views::ExportPort over runExport (pq/app/export_render.h). start() maps the
// window's ExportJob onto an ExportRequest (a whole-song range gets the tail: tailMaxSeconds 10, RB "Choices") and runs
// runExport on its own worker thread, so the UI thread never waits for a render; status() reads the worker's progress
// (an atomic) and, once it ended, its result (under a mutex). cancel() sets the flag runExport polls between chunks.
// One job at a time. The destructor cancels a running job and joins its thread (the job deletes its temp files).
//
// The port's methods are UI-thread calls; the worker only touches the atomics and, at its end, the result.

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <thread>

#include "pq/app/export_render.h"
#include "pq/views/export/export_port.h"

namespace pq::app {

// The request runExport gets for `job` (tests). `jit` as ExportRequest::jit.
ExportRequest exportRequestOf(const views::ExportJob& job, bool jit);

class ExportService final : public views::ExportPort {
public:
  // `engineRate`: the engine's sample rate now (the window's default). `jit` false: interpreter images (tests).
  explicit ExportService(std::function<uint32_t()> engineRate, bool jit = true);
  ~ExportService() override;
  ExportService(const ExportService&) = delete;
  ExportService& operator=(const ExportService&) = delete;

  // VP.4b: at start (UI thread) the export takes the live plugin states from `capture` and makes and destroys its
  // plugin instances through `mainThread` (the playback link's; the destructor drains it while it joins the worker).
  void setPlugins(std::function<PluginStates()> capture, MainThreadCalls* mainThread) {
    capture_ = std::move(capture);
    mainThread_ = mainThread;
  }

  // AF.3 (UI thread): true when an export starts, false at the first status() after it ended (its window or the shell polls).
  std::function<void(bool)> onRunning;

  uint32_t engineSampleRate() override;
  bool start(const views::ExportJob& job) override;
  views::ExportStatus status() override;
  void cancel() override;
  std::vector<std::string> existingFiles(const views::ExportJob& job) override;  // AU.app L4

private:
  std::function<uint32_t()> engineRate_;
  bool jit_;
  std::function<PluginStates()> capture_;  // VP.4b
  MainThreadCalls* mainThread_ = nullptr;
  std::thread worker_;
  bool told_ = false;  // onRunning(true) went out
  std::atomic<bool> running_{false};  // the worker has not returned yet (VP.4b: the destructor drains meanwhile)
  std::atomic<float> progress_{0.0f};
  std::atomic<bool> cancel_{false};
  std::mutex mutex_;
  views::ExportStatus result_;  // Running while the worker runs (under mutex_)
};

}  // namespace pq::app
