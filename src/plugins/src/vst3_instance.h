#pragma once

// VST3 side of PluginInstance (VP.3). Internal: only instance.cpp and describe.cpp include it.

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

class Vst3Instance {
public:
  // Creates class `uid` from the file at `path`.
  static Result<std::unique_ptr<Vst3Instance>> create(const std::string& path, const std::string& uid,
                                                      HostRequests& requests);
  ~Vst3Instance();

  Status activate(double sampleRate, uint32_t maxBlockFrames, bool offline = false);
  void deactivate();
  ProcessStatus process(const ProcessBlock& block) noexcept;  // RT-safe
  uint64_t droppedEvents() const noexcept;
  bool hasPendingParams() const noexcept;  // VP.4b, RT-safe

  Result<std::vector<uint8_t>> saveState();
  Status loadState(std::span<const uint8_t> blob);

  uint32_t paramCount();
  Result<ParamInfo> paramInfo(uint32_t index);
  std::vector<uint32_t> midiParams();  // deactivated
  double getParam(uint32_t id);
  void setParam(uint32_t id, double v);
  void setControllerParam(uint32_t id, double v);  // VP.13a (review M3): the edit controller only
  std::string paramText(uint32_t id, double v);    // BR.S: getParamStringByValue + the param's units
  std::string paramName(uint32_t id);              // BR.S: the title now (a table by id, read once until forgetParamInfo)
  void forgetParamInfo() noexcept;                 // BR.S: kParamTitlesChanged: the table is read again

  uint32_t latency();
  uint32_t tail();

  bool hasEditor();
  Status openEditor(void* parentHwnd);
  void closeEditor();
  bool editorOpen() const noexcept;
  EditorSize editorSize();
  bool editorCanResize();
  EditorSize setEditorSize(uint32_t w, uint32_t h);
  bool setEditorScale(double scale);
  // PB.6: forgets the editor without a call into it (its editor crashed or hung: never called again; leaked).
  void abandonEditor() noexcept;

  // The scanner's view (buses, tuning support; params / latency / tail through the calls above).
  void describeInto(PluginDescriptor& d);
  void rescanBuses();  // VP.13a (review L5): deactivated

  struct Impl;

private:
  explicit Vst3Instance(std::unique_ptr<Impl> impl);
  std::unique_ptr<Impl> impl_;
};

// Every audio-module class in a VST3 file (name, vendor, version, uid, category); the scanner instantiates each.
struct Vst3ClassEntry {
  std::string uid, name, vendor, version, subCategories;
};
Result<std::vector<Vst3ClassEntry>> listVst3Classes(const std::string& path);

}  // namespace pq::plugins
