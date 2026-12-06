#include "pq/plugins/instance.h"

#include <windows.h>
#include <ole2.h>

#include <malloc.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>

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
  if (onAudioThread()) return;
  if (const Wake* w = wake_.load(std::memory_order_acquire); w != nullptr && w->fn != nullptr) w->fn(w->user);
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
// VP.13a (review H1): every blob names the plugin it is from ("PQPS", u32 length, "<format>:<uid>", the format's own
// blob): a state never reaches another plugin's setState / state.load, whichever path brought it (an undo's cache, a
// preset, a project file).
namespace {
constexpr uint32_t kStateMagic = 0x53505150;  // "PQPS"
void putU32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
}
uint32_t getU32(std::span<const uint8_t> b, size_t at) {
  return uint32_t(b[at]) | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24;
}
}  // namespace

std::string stateIdentity(std::span<const uint8_t> blob) {
  if (blob.size() < 8 || getU32(blob, 0) != kStateMagic) return {};
  const uint32_t n = getU32(blob, 4);
  if (n > blob.size() - 8) return {};
  return std::string(reinterpret_cast<const char*>(blob.data() + 8), n);
}

Result<std::vector<uint8_t>> PluginInstance::saveState() {
  auto inner = PQ_PLUGIN_DISPATCH(saveState());
  if (!inner) return std::move(inner).error();
  const std::string id = desc_.key();
  std::vector<uint8_t> blob;
  blob.reserve(8 + id.size() + inner->size());
  putU32(blob, kStateMagic);
  putU32(blob, uint32_t(id.size()));
  blob.insert(blob.end(), id.begin(), id.end());
  blob.insert(blob.end(), inner->begin(), inner->end());
  return blob;
}

Status PluginInstance::loadState(std::span<const uint8_t> blob) {
  const std::string id = stateIdentity(blob);
  if (id.empty()) return Error{ErrorCode::Parse, "not a pqdaw plugin state"};
  if (id != desc_.key()) return Error{ErrorCode::InvalidArgument, "the state is another plugin's (" + id + ")"};
  return PQ_PLUGIN_DISPATCH(loadState(blob.subspan(8 + id.size())));
}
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

// ---- PB.6: the editor guard (instance.h) -----------------------------------------------------------------------------

namespace {
// The UI thread's editor call in progress, for the watchdog thread: gBusy is written only while gBusySince is 0 (by
// the UI thread, before it publishes the start with release); the watchdog copies it after an acquire of a non-zero
// start and checks the start again after copying.
std::atomic<uint64_t> gBusySince{0};                   // lint-static-ok: UI thread -> watchdog handoff (PB.6)
PluginInstance::BusyCall gBusy;                        // lint-static-ok: see gBusySince
std::atomic<uint64_t> gHungCall{0};                    // lint-static-ok: the watchdog's verdict (a call's start)
thread_local int tGuardDepth = 0;                      // lint-static-ok: per thread by design

uint64_t steadyNs() noexcept {
  return static_cast<uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count());
}

int sehFilter(unsigned long code, unsigned long* out) noexcept {
  *out = code;
  return EXCEPTION_EXECUTE_HANDLER;
}

// No object with a destructor in here (SEH and C++ unwinding do not mix in one function).
bool sehCall(void (*thunk)(void*), void* ctx, unsigned long* code) noexcept {
  __try {
    thunk(ctx);
    return true;
  } __except (sehFilter(GetExceptionCode(), code)) {
    return false;
  }
}

const char* exceptionName(unsigned long code) noexcept {
  switch (code) {
    case EXCEPTION_ACCESS_VIOLATION: return "an access violation";
    case EXCEPTION_STACK_OVERFLOW: return "a stack overflow";
    case EXCEPTION_ILLEGAL_INSTRUCTION: return "an illegal instruction";
    case EXCEPTION_INT_DIVIDE_BY_ZERO: return "a division by zero";
    case 0xE06D7363ul: return "a C++ exception";
    default: return "an exception";
  }
}
}  // namespace

void PluginInstance::markEditorCallHung(uint64_t startedNs) noexcept { gHungCall.store(startedNs, std::memory_order_release); }

PluginInstance::BusyCall PluginInstance::editorCallBusy() noexcept {
  BusyCall out;
  const uint64_t s = gBusySince.load(std::memory_order_acquire);
  if (s == 0) return out;
  std::memcpy(out.plugin, gBusy.plugin, sizeof out.plugin);
  std::memcpy(out.what, gBusy.what, sizeof out.what);
  out.patience = gBusy.patience;
  out.plugin[sizeof out.plugin - 1] = 0;
  out.what[sizeof out.what - 1] = 0;
  if (gBusySince.load(std::memory_order_acquire) != s) return BusyCall{};  // (it ended meanwhile: the copy may be torn)
  out.startedNs = s;
  return out;
}

uint64_t PluginInstance::steadyNowNs() noexcept { return steadyNs(); }
bool PluginInstance::inEditorCall() noexcept { return tGuardDepth != 0; }

PluginInstance::LoadWatch::LoadWatch(const std::string& plugin) noexcept : outer_(tGuardDepth++ == 0) {
  if (!outer_) return;
  std::snprintf(gBusy.plugin, sizeof gBusy.plugin, "%s", plugin.c_str());
  std::snprintf(gBusy.what, sizeof gBusy.what, "%s", "load");
  gBusy.patience = kLoadPatience;
  gBusySince.store(steadyNs(), std::memory_order_release);
}

PluginInstance::LoadWatch::~LoadWatch() {
  if (outer_) gBusySince.store(0, std::memory_order_release);
  --tGuardDepth;
}

bool PluginInstance::guardThunk(const char* what, void (*thunk)(void*), void* ctx, uint8_t patience) {
  const bool outer = tGuardDepth++ == 0;
  uint64_t start = 0;
  if (outer) {
    std::snprintf(gBusy.plugin, sizeof gBusy.plugin, "%s", desc_.name.c_str());
    std::snprintf(gBusy.what, sizeof gBusy.what, "%s", what);
    gBusy.patience = patience;
    start = steadyNs();
    gBusySince.store(start, std::memory_order_release);
  }
  unsigned long code = 0;
  const bool ok = sehCall(thunk, ctx, &code);
  const uint64_t took = outer ? steadyNs() - start : 0;
  if (outer) gBusySince.store(0, std::memory_order_release);
  --tGuardDepth;
  if (!ok) {
    if (code == EXCEPTION_STACK_OVERFLOW) (void)_resetstkoflw();  // the guard page back
    char buf[256];
    std::snprintf(buf, sizeof buf, "%s's editor crashed (%s in %s) and was closed; the plugin still plays. Restart pqdaw to open it again.",
                  desc_.name.c_str(), exceptionName(code), what);
    abandonEditor(EditorFault::Crashed, buf);
    return false;
  }
  if (outer && gHungCall.load(std::memory_order_acquire) == start && fault_ == EditorFault::None) {
    char buf[256];
    std::snprintf(buf, sizeof buf, "%s's editor stopped responding (%s took %.1f s) and was closed; the plugin still plays.",
                  desc_.name.c_str(), what, static_cast<double>(took) * 1e-9);
    abandonEditor(EditorFault::Hung, buf);
  }
  return true;
}

void PluginInstance::abandonEditor(EditorFault f, const std::string& text) {
  if (fault_ != EditorFault::None) return;
  fault_ = f;
  faultText_ = text;
  std::fprintf(stderr, "pqdaw: %s\n", text.c_str());
  if (vst3_) vst3_->abandonEditor();
  if (clap_) clap_->abandonEditor();
}

bool PluginInstance::hasEditor() {
  bool r = false;
  (void)guard("hasEditor", [&] { r = PQ_PLUGIN_DISPATCH(hasEditor()); });
  return r && fault_ == EditorFault::None;
}
Status PluginInstance::openEditor(void* parentHwnd) {
  if (fault_ != EditorFault::None) return Error{ErrorCode::Unsupported, faultText_};
  Status s = Ok{};
  if (!guard("openEditor", [&] { s = PQ_PLUGIN_DISPATCH(openEditor(parentHwnd)); }, kOpenPatience)) return Error{ErrorCode::Device, faultText_};
  if (fault_ != EditorFault::None) return Error{ErrorCode::Device, faultText_};  // (the user gave up on it: abandoned)
  return s;
}
void PluginInstance::closeEditor() {
  if (fault_ == EditorFault::None) (void)guard("closeEditor", [&] { PQ_PLUGIN_DISPATCH(closeEditor()); });
}
bool PluginInstance::editorOpen() const noexcept { return PQ_PLUGIN_DISPATCH(editorOpen()); }
EditorSize PluginInstance::editorSize() {
  EditorSize r;
  (void)guard("editorSize", [&] { r = PQ_PLUGIN_DISPATCH(editorSize()); });
  return r;
}
bool PluginInstance::editorCanResize() {
  bool r = false;
  (void)guard("editorCanResize", [&] { r = PQ_PLUGIN_DISPATCH(editorCanResize()); });
  return r;
}
EditorSize PluginInstance::setEditorSize(uint32_t w, uint32_t h) {
  EditorSize r;
  if (!guard("setEditorSize", [&] { r = PQ_PLUGIN_DISPATCH(setEditorSize(w, h)); })) return {};
  return r;
}
bool PluginInstance::setEditorScale(double scale) {
  bool r = false;
  (void)guard("setEditorScale", [&] { r = PQ_PLUGIN_DISPATCH(setEditorScale(scale)); });
  return r;
}
intptr_t PluginInstance::sendToEditor(void* hwnd, uint32_t msg, uintptr_t wp, intptr_t lp) {
  LRESULT r = 0;
  if (!guard("input", [&] { r = SendMessageW(static_cast<HWND>(hwnd), msg, static_cast<WPARAM>(wp), static_cast<LPARAM>(lp)); }))
    return 0;
  return static_cast<intptr_t>(r);
}

void PluginInstance::describeInto(PluginDescriptor& d) { PQ_PLUGIN_DISPATCH(describeInto(d)); }
void PluginInstance::rescanBuses() { PQ_PLUGIN_DISPATCH(rescanBuses()); }

void PluginInstance::setControllerParam(uint32_t id, double v) {
  if (vst3_) vst3_->setControllerParam(id, v);
}
void PluginInstance::rebuildParams() {
  if (clap_) clap_->rebuildParams();
  if (vst3_) vst3_->forgetParamInfo();
  ++infoSerial_;  // BR.S: the names are read again (paramName)
}
std::string PluginInstance::paramText(uint32_t id, double v) { return PQ_PLUGIN_DISPATCH(paramText(id, std::clamp(v, 0.0, 1.0))); }
std::string PluginInstance::paramName(uint32_t id) { return PQ_PLUGIN_DISPATCH(paramName(id)); }
void PluginInstance::requestStop() noexcept {
  if (clap_) clap_->requestStop();
}
bool PluginInstance::stopPending() const noexcept { return clap_ && clap_->stopPending(); }        // RT-safe
bool PluginInstance::processingStarted() const noexcept { return clap_ && clap_->processingStarted(); }  // RT-safe
void PluginInstance::stopOnAudioThread() noexcept {  // RT-safe
  if (!clap_) return;
  AudioThreadScope audio;
  clap_->stopOnAudioThread();
}

#undef PQ_PLUGIN_DISPATCH

}  // namespace pq::plugins
