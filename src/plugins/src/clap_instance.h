#pragma once

// CLAP side of PluginInstance (VP.3). Internal: only instance.cpp and describe.cpp include it.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "pq/core/result.h"
#include "pq/plugins/descriptor.h"
#include "pq/plugins/events.h"
#include "pq/plugins/host_requests.h"
#include "pq/plugins/instance.h"

namespace pq::plugins {

class ClapInstance {
public:
  static Result<std::unique_ptr<ClapInstance>> create(const std::string& path, const std::string& id,
                                                      HostRequests& requests);
  ~ClapInstance();

  Status activate(double sampleRate, uint32_t maxBlockFrames, bool offline = false);
  void deactivate();
  ProcessStatus process(const ProcessBlock& block) noexcept;  // RT-safe
  uint64_t droppedEvents() const noexcept;
  bool hasPendingParams() const noexcept;  // VP.4b, RT-safe

  Result<std::vector<uint8_t>> saveState();
  Status loadState(std::span<const uint8_t> blob);

  uint32_t paramCount();
  Result<ParamInfo> paramInfo(uint32_t index);
  double getParam(uint32_t id);
  void setParam(uint32_t id, double v);
  std::string paramText(uint32_t id, double v);  // BR.S: params.value_to_text of the plain value
  std::string paramName(uint32_t id);            // BR.S: get_info's name now (the table by id: rebuildParams)

  uint32_t latency();
  uint32_t tail();

  // Main thread: on_main_thread, params.flush while inactive, due timers.
  void pump(uint32_t flags);

  bool hasEditor();
  Status openEditor(void* parentHwnd);
  void closeEditor();
  bool editorOpen() const noexcept;
  EditorSize editorSize();
  bool editorCanResize();
  EditorSize setEditorSize(uint32_t w, uint32_t h);
  bool setEditorScale(double scale);
  void abandonEditor() noexcept;  // PB.6: as Vst3Instance's

  void describeInto(PluginDescriptor& d);
  void rescanBuses();  // VP.13a (review L5): deactivated

  // VP.13a (review M4): the id -> cookie / range table read again (no process call running).
  void rebuildParams();
  // VP.13a (review L1): stop_processing on the audio thread (PluginInstance::requestStop).
  void requestStop() noexcept;
  bool stopPending() const noexcept;        // RT-safe
  bool processingStarted() const noexcept;  // RT-safe
  void stopOnAudioThread() noexcept;        // RT-safe

  struct Impl;

private:
  explicit ClapInstance(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

struct ClapClassEntry {
  std::string id, name, vendor, version;
  bool instrument = false;
};
Result<std::vector<ClapClassEntry>> listClapClasses(const std::string& path);

}  // namespace pq::plugins
