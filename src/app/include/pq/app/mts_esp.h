#pragma once

// The MTS-ESP master (VP.11, docs/plans/VP.md "### VP.11"; ARCHITECTURE "Plugin hosting" → MTS-ESP).
//
// MTS-ESP (ODDSound) shares 128-key tuning tables between one master and any number of client plugins through LibMTS,
// a library the user installs (%CommonProgramFiles%\MTS-ESP\LIBMTS.dll). pqdaw is the master: its tables are the key
// maps the engine computes per block (pq/engine/mts_tables.h). The loader is adapted from the MTS-ESP SDK's
// Master/libMTSMaster.cpp (0BSD, commit f214739b; docs/DEPENDENCIES.md): the same exports by name, loaded dynamically
// (absent: available() is false with the reason, nothing crashes), but from a path the caller names (tests load a fake
// LibMTS) and only when first asked (the SDK's static object loads at program start).
//
//   enable(out)   loads the library (once), refuses when another master is registered (MTS_HasMaster) — with
//                 canReinitialise when LibMTS shares its tables between processes (MTS_HasIPC: a crashed master may
//                 have left the registration behind; reinitialise() resets LibMTS and registers) — else registers and
//                 starts the push thread.
//   push thread   below normal priority, wakes every 1 ms while the tables move, every 5 ms after 100 ms without a
//                 change (VP.13a, review L15; a high-resolution waitable timer, else the stop event's timeout), every
//                 50 ms then while LibMTS has no client (OPT I8): when
//                 the output's changes() moved, every table whose version moved goes to LibMTS — table 0 by MTS_SetNoteTunings, table
//                 k by MTS_SetMultiChannel(true, k) + MTS_SetMultiChannelNoteTunings (an unused one:
//                 MTS_SetMultiChannel(false, k)), unmapped keys filtered (MTS_FilterNote / ...MultiChannel) when the
//                 mapping changed; the scale name (setScaleName) when it changed. The audio thread never calls LibMTS
//                 (Q?-VP-i).
//   disable()     stops the thread, leaves the multi-channel tables, deregisters (also the destructor: app close).
//
// Threads: every method on the main thread (the push thread is internal).

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>

#include "pq/engine/mts_tables.h"

namespace pq::app {

// %CommonProgramFiles%\MTS-ESP\LIBMTS.dll (FOLDERID_ProgramFilesCommon, as the SDK); "" when the folder is unknown.
std::wstring defaultLibMtsPath();

class MtsEspMaster {
public:
  struct Status {
    bool available = false;        // the library loaded and has the master exports
    bool registered = false;       // we are the session's master
    bool canReinitialise = false;  // refused, and LibMTS uses IPC: a crashed master may hold the registration
    int clients = 0;               // MTS_GetNumClients (registered only)
    std::string message;           // why not available / why refused / "" when registered
    bool operator==(const Status&) const = default;
  };

  explicit MtsEspMaster(std::wstring libraryPath = defaultLibMtsPath());
  ~MtsEspMaster();
  MtsEspMaster(const MtsEspMaster&) = delete;
  MtsEspMaster& operator=(const MtsEspMaster&) = delete;

  // Registers as master and pushes `out` from now on (the header comment). Returns the status after it.
  Status enable(std::shared_ptr<const engine::MtsOutput> out);
  // After a refusal with canReinitialise: MTS_Reinitialize, then enable(out).
  Status reinitialise(std::shared_ptr<const engine::MtsOutput> out);
  void disable();
  // TB.5: another project's tables from now on, the registration kept (clients see one new tuning); nothing while not
  // registered.
  void setOutput(std::shared_ptr<const engine::MtsOutput> out);
  // Loads the library when not loaded yet (Preferences asks before anything is enabled).
  Status status();
  bool registered() const noexcept { return registered_; }

  // The scale name clients may show (the source's tuning name); pushed by the thread when it changed.
  void setScaleName(std::string name);

  // Tests: the output's changes() value the thread pushed last (0: nothing yet).
  uint64_t pushed() const noexcept { return pushed_.load(std::memory_order_acquire); }

private:
  struct Api;
  bool load();
  void run();

  std::wstring path_;
  std::unique_ptr<Api> api_;
  bool tried_ = false;
  std::string loadError_;
  bool registered_ = false;
  std::string refusal_;
  bool canReinit_ = false;
  std::shared_ptr<const engine::MtsOutput> out_;
  std::thread thread_;
  void* stopEvent_ = nullptr;  // HANDLE
  std::atomic<uint64_t> pushed_{0};
  std::mutex nameMutex_;
  std::string scaleName_;
  uint64_t nameSerial_ = 0;  // under nameMutex_
};

}  // namespace pq::app
