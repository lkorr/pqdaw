#include "pq/plugins/instance.h"

#include <windows.h>
#include <ole2.h>

#include <cstdio>

#include "clap_instance.h"
#include "vst3_instance.h"
#include "win_util.h"

namespace pq::plugins {

namespace {
thread_local uint32_t tAudioDepth = 0;  // AudioThreadScope nesting (constant-initialised)
}

AudioThreadScope::AudioThreadScope() noexcept { ++tAudioDepth; }
AudioThreadScope::~AudioThreadScope() noexcept { --tAudioDepth; }
bool onAudioThread() noexcept { return tAudioDepth != 0; }

namespace detail {

namespace {
// The calling thread's OLE state for plugins (enterPluginApartment): set on the first call, OleUninitialize at the
// thread's end when this initialised it.
struct ThreadApartment {
  HRESULT hr = E_PENDING;
  ThreadApartment() : hr(OleInitialize(nullptr)) {}
  ~ThreadApartment() {
    if (SUCCEEDED(hr)) OleUninitialize();
  }
  ThreadApartment(const ThreadApartment&) = delete;
  ThreadApartment& operator=(const ThreadApartment&) = delete;
};
}  // namespace

Status enterPluginApartment() {
  thread_local ThreadApartment apartment;  // lint-static-ok: main thread only, per thread by design
  if (SUCCEEDED(apartment.hr)) return Ok{};
  char msg[160];
  std::snprintf(msg, sizeof msg, "plugins need an OLE single-threaded apartment on the loading thread (OleInitialize: 0x%08lx)",
                static_cast<unsigned long>(apartment.hr));
  return Error{ErrorCode::Unsupported, msg};
}

}  // namespace detail

void HostRequests::wake() noexcept {
  if (waker_ && !onAudioThread()) waker_(wakerUser_);
}

bool parseVst3Uid(const std::string& hex, uint8_t out[16]) noexcept {
  if (hex.size() != 32) return false;
  const auto nib = [](char c) -> int {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
  };
  for (int i = 0; i < 16; ++i) {
    const int hi = nib(hex[size_t(2 * i)]), lo = nib(hex[size_t(2 * i + 1)]);
    if (hi < 0 || lo < 0) return false;
    out[i] = uint8_t(hi << 4 | lo);
  }
  return true;
}

std::string vst3UidHex(const uint8_t tuid[16]) {
  char buf[33];
  for (int i = 0; i < 16; ++i) std::snprintf(buf + 2 * i, 3, "%02X", tuid[i]);
  return std::string(buf, 32);
}

// ---- facade ---------------------------------------------------------------------------------------------------------

#define PQ_PLUGIN_DISPATCH(call) (format_ == PluginFormat::Vst3 ? vst3_->call : clap_->call)

Result<std::unique_ptr<PluginInstance>> PluginInstance::create(const PluginDescriptor& d) {
  std::unique_ptr<PluginInstance> p(new PluginInstance());
  p->format_ = d.format;
  p->desc_ = d;
  if (d.format == PluginFormat::Vst3) {
    auto v = Vst3Instance::create(d.path, d.uid, p->requests_);
    if (!v) return std::move(v).error();
    p->vst3_ = std::move(*v);
  } else {
    auto c = ClapInstance::create(d.path, d.uid, p->requests_);
    if (!c) return std::move(c).error();
    p->clap_ = std::move(*c);
  }
  return p;
}

PluginInstance::~PluginInstance() = default;  // the format object deactivates, closes its editor and unloads

Status PluginInstance::activate(double sampleRate, uint32_t maxBlockFrames, bool offline) {
  if (sampleRate <= 0 || maxBlockFrames == 0) return Error{ErrorCode::InvalidArgument, "activate: bad rate or block"};
  active_ = false;
  Status s = PQ_PLUGIN_DISPATCH(activate(sampleRate, maxBlockFrames, offline));
  active_ = s.ok();
  return s;
}

void PluginInstance::deactivate() {
  PQ_PLUGIN_DISPATCH(deactivate());
  active_ = false;
}

ProcessStatus PluginInstance::process(const ProcessBlock& block) noexcept {  // RT-safe
  AudioThreadScope audio;
  return format_ == PluginFormat::Vst3 ? vst3_->process(block) : clap_->process(block);
}

uint64_t PluginInstance::droppedEvents() const noexcept { return PQ_PLUGIN_DISPATCH(droppedEvents()); }
bool PluginInstance::hasPendingParams() const noexcept { return PQ_PLUGIN_DISPATCH(hasPendingParams()); }  // RT-safe
Result<std::vector<uint8_t>> PluginInstance::saveState() { return PQ_PLUGIN_DISPATCH(saveState()); }
Status PluginInstance::loadState(std::span<const uint8_t> blob) { return PQ_PLUGIN_DISPATCH(loadState(blob)); }
uint32_t PluginInstance::paramCount() { return PQ_PLUGIN_DISPATCH(paramCount()); }
Result<ParamInfo> PluginInstance::paramInfo(uint32_t index) { return PQ_PLUGIN_DISPATCH(paramInfo(index)); }
double PluginInstance::getParam(uint32_t id) { return PQ_PLUGIN_DISPATCH(getParam(id)); }
void PluginInstance::setParam(uint32_t id, double v) { PQ_PLUGIN_DISPATCH(setParam(id, v)); }
uint32_t PluginInstance::latency() { return PQ_PLUGIN_DISPATCH(latency()); }
uint32_t PluginInstance::tail() { return PQ_PLUGIN_DISPATCH(tail()); }

uint32_t PluginInstance::pumpMainThread() {
  const uint32_t flags = requests_.takeFlags();
  if (clap_) clap_->pump(flags);
  return flags;
}

bool PluginInstance::hasEditor() { return PQ_PLUGIN_DISPATCH(hasEditor()); }
Status PluginInstance::openEditor(void* parentHwnd) { return PQ_PLUGIN_DISPATCH(openEditor(parentHwnd)); }
void PluginInstance::closeEditor() { PQ_PLUGIN_DISPATCH(closeEditor()); }
bool PluginInstance::editorOpen() const noexcept { return PQ_PLUGIN_DISPATCH(editorOpen()); }
EditorSize PluginInstance::editorSize() { return PQ_PLUGIN_DISPATCH(editorSize()); }
bool PluginInstance::editorCanResize() { return PQ_PLUGIN_DISPATCH(editorCanResize()); }
EditorSize PluginInstance::setEditorSize(uint32_t w, uint32_t h) { return PQ_PLUGIN_DISPATCH(setEditorSize(w, h)); }
bool PluginInstance::setEditorScale(double scale) { return PQ_PLUGIN_DISPATCH(setEditorScale(scale)); }

void PluginInstance::describeInto(PluginDescriptor& d) { PQ_PLUGIN_DISPATCH(describeInto(d)); }

#undef PQ_PLUGIN_DISPATCH

}  // namespace pq::plugins
