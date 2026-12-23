// CLAP hosting (VP.3): one clap_host per instance (host_data = Impl) with thread-check, log, params, latency, tail,
// state, gui, timer-support, audio-ports and note-ports; fixed-capacity input / output event lists for process.

#include "clap_instance.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <map>
#include <mutex>
#include <thread>

#include <clap/clap.h>

#include "call_guard.h"
#include "mono_bus.h"
#include "pq/core/mpsc_queue.h"
#include "pq/core/rt_scope.h"
#include "win_util.h"

namespace pq::plugins {

namespace {

// ---- loaded files (entry->init once per load, deinit with the last instance) -------------------------------------------

struct ClapModule {
  HMODULE dll = nullptr;
  const clap_plugin_entry_t* entry = nullptr;
  const clap_plugin_factory_t* factory = nullptr;
  uint32_t refs = 0;
};
std::mutex gClapMutex;
std::map<std::string, ClapModule> gClapModules;

Result<ClapModule*> acquireModule(const std::string& path) {
  if (Status ole = detail::enterPluginApartment(); !ole) return std::move(ole).error();
  std::lock_guard lock(gClapMutex);
  ClapModule& m = gClapModules[path];
  if (m.refs == 0) {
    m.dll = LoadLibraryW(detail::widen(path).c_str());
    if (!m.dll) {
      gClapModules.erase(path);
      return Error{ErrorCode::Io, "CLAP: cannot load " + path};
    }
    m.entry = reinterpret_cast<const clap_plugin_entry_t*>(GetProcAddress(m.dll, "clap_entry"));
    if (!m.entry || !clap_version_is_compatible(m.entry->clap_version) || !m.entry->init(path.c_str())) {
      FreeLibrary(m.dll);
      gClapModules.erase(path);
      return Error{ErrorCode::Device, "CLAP: " + path + " has no compatible clap_entry or its init failed"};
    }
    m.factory = static_cast<const clap_plugin_factory_t*>(m.entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (!m.factory) {
      m.entry->deinit();
      FreeLibrary(m.dll);
      gClapModules.erase(path);
      return Error{ErrorCode::Unsupported, "CLAP: " + path + " has no plugin factory"};
    }
  }
  ++m.refs;
  return &m;
}

void releaseModule(const std::string& path) {
  std::lock_guard lock(gClapMutex);
  auto it = gClapModules.find(path);
  if (it == gClapModules.end() || --it->second.refs > 0) return;
  it->second.entry->deinit();
  FreeLibrary(it->second.dll);
  gClapModules.erase(it);
}

union ClapEvent {
  clap_event_header_t header;
  clap_event_note_t note;
  clap_event_note_expression_t expr;
  clap_event_param_value_t param;
  clap_event_midi_t midi;
};

struct ParamEntry {
  clap_id id = 0;
  void* cookie = nullptr;
  double min = 0, max = 1;
  std::string name;  // BR.S: as the plugin reported it when the table was built (paramName)
};

constexpr uint32_t kStateMagic = 0x50414C43;  // "CLAP"

}  // namespace

struct ClapInstance::Impl {
  explicit Impl(HostRequests& r) : requests(r), pending(1024) {}

  HostRequests& requests;
  std::string path;
  ClapModule* module = nullptr;
  clap_host_t host{};
  const clap_plugin_t* plugin = nullptr;
  std::thread::id mainThread;

  const clap_plugin_params_t* params = nullptr;
  const clap_plugin_audio_ports_t* audioPorts = nullptr;
  const clap_plugin_note_ports_t* notePorts = nullptr;
  const clap_plugin_latency_t* latencyExt = nullptr;
  const clap_plugin_tail_t* tailExt = nullptr;
  const clap_plugin_state_t* state = nullptr;
  const clap_plugin_gui_t* gui = nullptr;
  const clap_plugin_timer_support_t* timer = nullptr;
  bool guiCreated = false;

  // Ports.
  struct Port {
    uint32_t channels = 0;
    bool main = false;
  };
  std::vector<Port> ins, outs;
  int32_t mainIn = -1, sideIn = -1, mainOut = -1;
  uint32_t noteIns = 0;
  bool clapDialect = false;

  // RT tables.
  bool active = false;
  // start_processing ran (audio thread) and stop_processing did not since; VP.13a (review L1): stopReq - the next
  // process call stops instead (requestStop), cleared by activate / deactivate.
  std::atomic<bool> processing{false}, stopReq{false};
  uint32_t maxBlock = 0;
  double sampleRate = 48000;
  int64_t steadyTime = 0;
  std::vector<clap_audio_buffer_t> inBufs, outBufs;
  std::vector<std::vector<float*>> inPtrs, outPtrs;
  std::vector<float> silence;
  std::vector<float> monoIn, monoSide;  // what a one-channel input hears (mono_bus.h)
  std::vector<std::vector<float>> scratch;
  std::vector<float*> mainOutScratch;
  std::vector<ClapEvent> events;
  uint32_t eventCount = 0;
  std::atomic<uint64_t> dropped{0};  // VP.13a (review L3): counted on the audio and the main thread
  std::vector<ParamEntry> paramTable;  // sorted by id
  clap_input_events_t inEvents{};
  clap_output_events_t outEvents{};
  clap_event_transport_t transport{};

  struct PendingParam {
    uint32_t id = 0;
    double value = 0;
  };
  MpscQueue<PendingParam> pending;

  // Timers (main thread).
  struct Timer {
    clap_id id;
    uint32_t periodMs;
    std::chrono::steady_clock::time_point next;
  };
  std::vector<Timer> timers;
  clap_id nextTimer = 1;

  const ParamEntry* findParam(clap_id id) const noexcept {  // RT-safe
    auto it = std::lower_bound(paramTable.begin(), paramTable.end(), id,
                               [](const ParamEntry& p, clap_id v) { return p.id < v; });
    return it != paramTable.end() && it->id == id ? &*it : nullptr;
  }
  double toPlain(const ParamEntry* p, double v) const noexcept { return p ? p->min + v * (p->max - p->min) : v; }
  double toNorm(const ParamEntry* p, double v) const noexcept {
    return p && p->max > p->min ? std::clamp((v - p->min) / (p->max - p->min), 0.0, 1.0) : v;
  }
  void buildParamTable();
  void readPorts();  // VP.13a (review L5): audio and note ports (create, rescanBuses)
  bool pushEvent(const ClapEvent& e) noexcept {
    if (eventCount >= events.size()) {
      dropped.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    events[eventCount++] = e;
    return true;
  }
  void pushParamValue(uint32_t time, clap_id id, double norm) noexcept {
    const ParamEntry* p = findParam(id);
    ClapEvent e{};
    e.param.header = {sizeof(clap_event_param_value_t), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
    e.param.param_id = id;
    e.param.cookie = p ? p->cookie : nullptr;
    e.param.note_id = -1;
    e.param.port_index = -1;
    e.param.channel = -1;
    e.param.key = -1;
    e.param.value = toPlain(p, norm);
    pushEvent(e);
  }
};

namespace {

ClapInstance::Impl& self(const clap_host_t* h) { return *static_cast<ClapInstance::Impl*>(h->host_data); }

// ---- host callbacks ----------------------------------------------------------------------------------------------------

const clap_host_thread_check_t kThreadCheck{
    [](const clap_host_t* h) -> bool { return std::this_thread::get_id() == self(h).mainThread; },
    [](const clap_host_t*) -> bool { return onAudioThread(); }};
const clap_host_log_t kLog{[](const clap_host_t*, clap_log_severity, const char*) {}};
const clap_host_params_t kParams{
    [](const clap_host_t* h, clap_param_rescan_flags f) {  // VP.13a (review M4): INFO / ALL rebuild the table
      self(h).requests.raise(request::kParamsChanged |
                             ((f & (CLAP_PARAM_RESCAN_INFO | CLAP_PARAM_RESCAN_ALL)) != 0 ? request::kParamInfoChanged : 0u));
    },
    [](const clap_host_t*, clap_id, clap_param_clear_flags) {},
    [](const clap_host_t* h) { self(h).requests.raise(request::kParamFlush); }};
const clap_host_latency_t kLatency{[](const clap_host_t* h) { self(h).requests.raise(request::kLatencyChanged); }};
const clap_host_tail_t kTail{[](const clap_host_t* h) { self(h).requests.raise(request::kTailChanged); }};
const clap_host_state_t kState{[](const clap_host_t* h) { self(h).requests.raise(request::kStateDirty); }};
const clap_host_gui_t kGui{
    [](const clap_host_t*) {},
    [](const clap_host_t* h, uint32_t w, uint32_t ht) -> bool {
      self(h).requests.raiseGuiResize(w, ht);
      return true;
    },
    [](const clap_host_t*) -> bool { return false; },
    [](const clap_host_t*) -> bool { return false; },
    [](const clap_host_t* h, bool) { self(h).requests.raise(request::kGuiClosed); }};
const clap_host_timer_support_t kTimers{
    [](const clap_host_t* h, uint32_t periodMs, clap_id* id) -> bool {
      auto& m = self(h);
      *id = m.nextTimer++;
      m.timers.push_back({*id, std::max(1u, periodMs), std::chrono::steady_clock::now()});
      return true;
    },
    [](const clap_host_t* h, clap_id id) -> bool {
      auto& t = self(h).timers;
      const auto n = t.size();
      std::erase_if(t, [&](const ClapInstance::Impl::Timer& x) { return x.id == id; });
      return t.size() != n;
    }};
const clap_host_audio_ports_t kAudioPorts{[](const clap_host_t*, uint32_t) -> bool { return false; },
                                         [](const clap_host_t* h, uint32_t) { self(h).requests.raise(request::kRestart); }};
const clap_host_note_ports_t kNotePorts{[](const clap_host_t*) -> uint32_t { return CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI; },
                                       [](const clap_host_t* h, uint32_t) { self(h).requests.raise(request::kRestart); }};

const void* getExtension(const clap_host_t*, const char* id) {
  if (!std::strcmp(id, CLAP_EXT_THREAD_CHECK)) return &kThreadCheck;
  if (!std::strcmp(id, CLAP_EXT_LOG)) return &kLog;
  if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &kParams;
  if (!std::strcmp(id, CLAP_EXT_LATENCY)) return &kLatency;
  if (!std::strcmp(id, CLAP_EXT_TAIL)) return &kTail;
  if (!std::strcmp(id, CLAP_EXT_STATE)) return &kState;
  if (!std::strcmp(id, CLAP_EXT_GUI)) return &kGui;
  if (!std::strcmp(id, CLAP_EXT_TIMER_SUPPORT)) return &kTimers;
  if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &kAudioPorts;
  if (!std::strcmp(id, CLAP_EXT_NOTE_PORTS)) return &kNotePorts;
  return nullptr;
}

// Event lists (called by the plugin from inside process / flush).
uint32_t inSize(const clap_input_events_t* l) {
  RtScope rt;
  return static_cast<const ClapInstance::Impl*>(l->ctx)->eventCount;
}
const clap_event_header_t* inGet(const clap_input_events_t* l, uint32_t i) {
  RtScope rt;
  auto* m = static_cast<const ClapInstance::Impl*>(l->ctx);
  return i < m->eventCount ? &m->events[i].header : nullptr;
}
bool outPush(const clap_output_events_t* l, const clap_event_header_t* e) {
  RtScope rt;
  auto* m = static_cast<ClapInstance::Impl*>(l->ctx);
  if (e->space_id != CLAP_CORE_EVENT_SPACE_ID) return true;
  switch (e->type) {
    case CLAP_EVENT_PARAM_GESTURE_BEGIN:
    case CLAP_EVENT_PARAM_GESTURE_END: {
      const auto* g = reinterpret_cast<const clap_event_param_gesture_t*>(e);
      m->requests.pushEdit({e->type == CLAP_EVENT_PARAM_GESTURE_BEGIN ? ParamEdit::Kind::Begin : ParamEdit::Kind::End,
                            g->param_id, 0});
      break;
    }
    case CLAP_EVENT_PARAM_VALUE: {
      const auto* p = reinterpret_cast<const clap_event_param_value_t*>(e);
      m->requests.pushEdit({ParamEdit::Kind::Value, p->param_id, m->toNorm(m->findParam(p->param_id), p->value)});
      break;
    }
    default: break;  // note end, MIDI out: not used yet
  }
  return true;
}

void putU32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
}

}  // namespace

void ClapInstance::Impl::buildParamTable() {
  paramTable.clear();
  if (!params) return;
  const uint32_t n = params->count(plugin);
  paramTable.reserve(n);
  for (uint32_t i = 0; i < n; ++i) {
    clap_param_info_t info{};
    if (params->get_info(plugin, i, &info)) paramTable.push_back({info.id, info.cookie, info.min_value, info.max_value, info.name});
  }
  std::sort(paramTable.begin(), paramTable.end(), [](const ParamEntry& a, const ParamEntry& b) { return a.id < b.id; });
}

Result<std::vector<ClapClassEntry>> listClapClasses(const std::string& path) {
  auto m = acquireModule(path);
  if (!m) return std::move(m).error();
  std::vector<ClapClassEntry> out;
  const auto* f = (*m)->factory;
  const uint32_t n = f->get_plugin_count(f);
  for (uint32_t i = 0; i < n; ++i) {
    const clap_plugin_descriptor_t* d = f->get_plugin_descriptor(f, i);
    if (!d || !d->id) continue;
    ClapClassEntry e{d->id, d->name ? d->name : d->id, d->vendor ? d->vendor : "", d->version ? d->version : ""};
    for (const char* const* feat = d->features; feat && *feat; ++feat)
      if (!std::strcmp(*feat, CLAP_PLUGIN_FEATURE_INSTRUMENT)) e.instrument = true;
    out.push_back(std::move(e));
  }
  releaseModule(path);
  return out;
}

ClapInstance::ClapInstance(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

ClapInstance::~ClapInstance() {
  if (!impl_) return;
  closeEditor();
  deactivate();
  if (impl_->plugin) impl_->plugin->destroy(impl_->plugin);
  if (impl_->module) releaseModule(impl_->path);
}

Result<std::unique_ptr<ClapInstance>> ClapInstance::create(const std::string& path, const std::string& id,
                                                           HostRequests& requests) {
  auto mod = acquireModule(path);
  if (!mod) return std::move(mod).error();
  auto impl = std::make_unique<Impl>(requests);
  impl->path = path;
  impl->module = *mod;
  impl->mainThread = std::this_thread::get_id();
  clap_host_t& h = impl->host;
  h.clap_version = CLAP_VERSION;
  h.host_data = impl.get();
  h.name = "pqdaw";
  h.vendor = "pqdaw";
  h.url = "";
  h.version = "0.0.1";
  h.get_extension = getExtension;
  h.request_restart = [](const clap_host_t* x) { self(x).requests.raise(request::kRestart); };
  h.request_process = [](const clap_host_t* x) { self(x).requests.raise(request::kProcess); };
  h.request_callback = [](const clap_host_t* x) { self(x).requests.raise(request::kCallback); };
  impl->inEvents = {impl.get(), inSize, inGet};
  impl->outEvents = {impl.get(), outPush};

  const auto* f = impl->module->factory;
  impl->plugin = f->create_plugin(f, &impl->host, id.c_str());
  std::unique_ptr<ClapInstance> inst(new ClapInstance(std::move(impl)));
  Impl& m = *inst->impl_;
  if (!m.plugin) return Error{ErrorCode::NotFound, "CLAP: no plugin " + id + " in " + path};
  if (!m.plugin->init(m.plugin)) {
    m.plugin->destroy(m.plugin);
    m.plugin = nullptr;
    return Error{ErrorCode::Device, "CLAP: " + id + " failed to initialise"};
  }
  const auto ext = [&](const char* name) { return m.plugin->get_extension(m.plugin, name); };
  m.params = static_cast<const clap_plugin_params_t*>(ext(CLAP_EXT_PARAMS));
  m.audioPorts = static_cast<const clap_plugin_audio_ports_t*>(ext(CLAP_EXT_AUDIO_PORTS));
  m.notePorts = static_cast<const clap_plugin_note_ports_t*>(ext(CLAP_EXT_NOTE_PORTS));
  m.latencyExt = static_cast<const clap_plugin_latency_t*>(ext(CLAP_EXT_LATENCY));
  m.tailExt = static_cast<const clap_plugin_tail_t*>(ext(CLAP_EXT_TAIL));
  m.state = static_cast<const clap_plugin_state_t*>(ext(CLAP_EXT_STATE));
  m.gui = static_cast<const clap_plugin_gui_t*>(ext(CLAP_EXT_GUI));
  m.timer = static_cast<const clap_plugin_timer_support_t*>(ext(CLAP_EXT_TIMER_SUPPORT));

  m.readPorts();
  m.buildParamTable();  // VP.13a (review L4): built here and at activate, never lazily while active
  return inst;
}

void ClapInstance::Impl::readPorts() {
  ins.clear();
  outs.clear();
  mainIn = sideIn = mainOut = -1;
  noteIns = 0;
  clapDialect = false;
  if (audioPorts) {
    for (int dir = 0; dir < 2; ++dir) {
      const bool isIn = dir == 0;
      auto& ports = isIn ? ins : outs;
      const uint32_t n = audioPorts->count(plugin, isIn);
      for (uint32_t i = 0; i < n; ++i) {
        clap_audio_port_info_t info{};
        if (!audioPorts->get(plugin, i, isIn, &info)) info.channel_count = 0;
        ports.push_back({info.channel_count, (info.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0});
      }
    }
  }
  for (int32_t i = 0; i < int32_t(ins.size()); ++i) {
    if (ins[size_t(i)].main && mainIn < 0) mainIn = i;
    else if (!ins[size_t(i)].main && sideIn < 0) sideIn = i;
  }
  if (mainIn < 0 && sideIn == 0 && ins.size() == 1) std::swap(mainIn, sideIn);  // a lone unflagged input
  for (int32_t i = 0; i < int32_t(outs.size()); ++i)
    if (outs[size_t(i)].main && mainOut < 0) mainOut = i;
  if (mainOut < 0 && !outs.empty()) mainOut = 0;
  if (notePorts) {
    noteIns = notePorts->count(plugin, true);
    for (uint32_t i = 0; i < noteIns; ++i) {
      clap_note_port_info_t info{};
      if (notePorts->get(plugin, i, true, &info) && (info.supported_dialects & CLAP_NOTE_DIALECT_CLAP)) clapDialect = true;
    }
  }
}

void ClapInstance::rescanBuses() {
  if (!impl_->active) impl_->readPorts();
}

void ClapInstance::rebuildParams() { impl_->buildParamTable(); }

void ClapInstance::requestStop() noexcept {
  if (impl_->active) impl_->stopReq.store(true, std::memory_order_release);
}
bool ClapInstance::stopPending() const noexcept { return impl_->stopReq.load(std::memory_order_acquire); }  // RT-safe
bool ClapInstance::processingStarted() const noexcept {  // RT-safe
  return impl_->processing.load(std::memory_order_acquire);
}
void ClapInstance::stopOnAudioThread() noexcept {  // RT-safe
  Impl& m = *impl_;
  if (!m.processing.load(std::memory_order_relaxed)) return;
  {
    detail::PluginCallGuard guard;
    m.plugin->stop_processing(m.plugin);
  }
  m.processing.store(false, std::memory_order_release);
}

void ClapInstance::describeInto(PluginDescriptor& d) {
  Impl& m = *impl_;
  d.mainIn = m.mainIn >= 0 ? m.ins[size_t(m.mainIn)].channels : 0;
  d.sidechainIn = m.sideIn >= 0 ? m.ins[size_t(m.sideIn)].channels : 0;
  d.mainOut = m.mainOut >= 0 ? m.outs[size_t(m.mainOut)].channels : 0;
  d.noteIn = m.noteIns;
  // The CLAP note dialect can carry CLAP_NOTE_EXPRESSION_TUNING; whether the plugin honours it is what the scanner
  // hears (VP.13a, review M2: PluginDescriptor::noteTuningVerified).
  d.noteExpressionTuning = m.clapDialect;
}

Status ClapInstance::activate(double sampleRate, uint32_t maxBlockFrames, bool offline) {
  Impl& m = *impl_;
  if (m.active) deactivate();
  // VP.4: an offline render (CLAP render extension; a plugin without it renders as in realtime).
  if (const auto* render = static_cast<const clap_plugin_render_t*>(m.plugin->get_extension(m.plugin, CLAP_EXT_RENDER)))
    render->set(m.plugin, offline ? CLAP_RENDER_OFFLINE : CLAP_RENDER_REALTIME);
  m.buildParamTable();
  m.maxBlock = maxBlockFrames;
  m.sampleRate = sampleRate;
  m.silence.assign(maxBlockFrames, 0.0f);
  m.monoIn.assign(maxBlockFrames, 0.0f);
  m.monoSide.assign(maxBlockFrames, 0.0f);
  size_t outChannels = 0;
  for (const auto& p : m.outs) outChannels += p.channels;
  m.scratch.assign(outChannels, std::vector<float>(maxBlockFrames, 0.0f));
  m.inBufs.assign(m.ins.size(), clap_audio_buffer_t{});
  m.outBufs.assign(m.outs.size(), clap_audio_buffer_t{});
  m.inPtrs.assign(m.ins.size(), {});
  m.outPtrs.assign(m.outs.size(), {});
  for (size_t i = 0; i < m.ins.size(); ++i) {
    m.inPtrs[i].assign(m.ins[i].channels, m.silence.data());
    m.inBufs[i].data32 = m.inPtrs[i].data();
    m.inBufs[i].channel_count = m.ins[i].channels;
  }
  size_t s = 0;
  for (size_t i = 0; i < m.outs.size(); ++i) {
    m.outPtrs[i].resize(m.outs[i].channels);
    for (auto& p : m.outPtrs[i]) p = m.scratch[s++].data();
    if (int32_t(i) == m.mainOut) m.mainOutScratch = m.outPtrs[i];
    m.outBufs[i].data32 = m.outPtrs[i].data();
    m.outBufs[i].channel_count = m.outs[i].channels;
  }
  m.events.assign(kMaxEventsPerBlock, ClapEvent{});
  m.eventCount = 0;
  if (!m.plugin->activate(m.plugin, sampleRate, 1, maxBlockFrames))
    return Error{ErrorCode::Device, "CLAP: activate failed"};
  m.active = true;
  m.processing.store(false, std::memory_order_relaxed);  // start_processing on the audio thread, at the first block
  m.stopReq.store(false, std::memory_order_release);
  return Ok{};
}

void ClapInstance::deactivate() {
  Impl& m = *impl_;
  if (!m.active) return;
  if (m.processing.load(std::memory_order_acquire)) {
    // No audio call stopped it (requestStop, review L1: the device is closed, an offline render) and the audio thread
    // no longer calls this instance (the caller's contract): stop it from here, marked as audio.
    AudioThreadScope audio;
    m.plugin->stop_processing(m.plugin);
    m.processing.store(false, std::memory_order_relaxed);
  }
  m.stopReq.store(false, std::memory_order_relaxed);
  m.plugin->deactivate(m.plugin);
  m.active = false;
}

uint64_t ClapInstance::droppedEvents() const noexcept { return impl_->dropped.load(std::memory_order_relaxed); }
bool ClapInstance::hasPendingParams() const noexcept { return impl_->pending.ready(); }  // RT-safe

ProcessStatus ClapInstance::process(const ProcessBlock& b) noexcept {  // RT-safe
  Impl& m = *impl_;
  const auto clearOut = [&] {
    for (uint32_t c = 0; c < b.outChannels; ++c) std::memset(b.out[c], 0, sizeof(float) * b.frames);
  };
  if (!m.active || b.frames > m.maxBlock) {
    clearOut();
    return ProcessStatus::NotActive;
  }
  if (m.stopReq.load(std::memory_order_acquire)) {  // VP.13a (review L1): stop here, on the audio thread
    stopOnAudioThread();
    clearOut();
    return ProcessStatus::NotActive;
  }
  bool usesSilence = false;
  if (m.mainIn >= 0) {
    auto& p = m.inPtrs[size_t(m.mainIn)];
    if (p.size() == 1 && b.inChannels > 1) p[0] = monoOf(b.in, b.frames, m.monoIn);
    else for (size_t c = 0; c < p.size(); ++c) {
      p[c] = c < b.inChannels ? const_cast<float*>(b.in[c]) : m.silence.data();
      usesSilence |= c >= b.inChannels;
    }
  }
  if (m.sideIn >= 0) {
    auto& p = m.inPtrs[size_t(m.sideIn)];
    if (p.size() == 1 && b.sidechainChannels > 1) p[0] = monoOf(b.sidechain, b.frames, m.monoSide);
    else for (size_t c = 0; c < p.size(); ++c) {
      p[c] = c < b.sidechainChannels ? const_cast<float*>(b.sidechain[c]) : m.silence.data();
      usesSilence |= c >= b.sidechainChannels;
    }
  }
  if (usesSilence || m.ins.size() > 2) std::memset(m.silence.data(), 0, sizeof(float) * b.frames);
  if (m.mainOut >= 0) {
    auto& p = m.outPtrs[size_t(m.mainOut)];
    for (size_t c = 0; c < p.size(); ++c) p[c] = c < b.outChannels ? b.out[c] : m.mainOutScratch[c];
  }
  for (auto& bb : m.inBufs) bb.constant_mask = 0;

  // Events: pending setParam values first (offset 0), then the block's (already sorted).
  m.eventCount = 0;
  Impl::PendingParam pp;
  while (m.pending.tryPop(pp)) m.pushParamValue(0, pp.id, pp.value);
  for (uint32_t i = 0; i < b.eventCount; ++i) {
    const PluginEvent& e = b.events[i];
    const uint32_t t = std::min(e.offset, b.frames ? b.frames - 1 : 0);
    ClapEvent ce{};
    switch (e.kind) {
      case PluginEvent::Kind::NoteOn:
      case PluginEvent::Kind::NoteOff:
        ce.note.header = {sizeof(clap_event_note_t), t, CLAP_CORE_EVENT_SPACE_ID,
                          uint16_t(e.kind == PluginEvent::Kind::NoteOn ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), 0};
        ce.note.note_id = e.noteId;
        ce.note.port_index = 0;
        ce.note.channel = e.channel;
        ce.note.key = e.key;
        ce.note.velocity = e.value;
        m.pushEvent(ce);
        break;
      case PluginEvent::Kind::NoteExpression: {
        clap_note_expression id = CLAP_NOTE_EXPRESSION_TUNING;
        switch (e.expr) {
          case NoteExpr::Tuning: id = CLAP_NOTE_EXPRESSION_TUNING; break;
          case NoteExpr::Volume: id = CLAP_NOTE_EXPRESSION_VOLUME; break;
          case NoteExpr::Pan: id = CLAP_NOTE_EXPRESSION_PAN; break;
          case NoteExpr::Pressure: id = CLAP_NOTE_EXPRESSION_PRESSURE; break;
          case NoteExpr::Brightness: id = CLAP_NOTE_EXPRESSION_BRIGHTNESS; break;
          case NoteExpr::Vibrato: id = CLAP_NOTE_EXPRESSION_VIBRATO; break;
          case NoteExpr::Expression: id = CLAP_NOTE_EXPRESSION_EXPRESSION; break;
        }
        ce.expr.header = {sizeof(clap_event_note_expression_t), t, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_EXPRESSION, 0};
        ce.expr.expression_id = id;
        ce.expr.note_id = e.noteId;
        ce.expr.port_index = 0;
        ce.expr.channel = e.channel;
        ce.expr.key = e.key;
        ce.expr.value = e.value;
        m.pushEvent(ce);
        break;
      }
      case PluginEvent::Kind::ChannelBend:
      case PluginEvent::Kind::ChannelPressure:
      case PluginEvent::Kind::Cc: {
        ce.midi.header = {sizeof(clap_event_midi_t), t, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
        ce.midi.port_index = 0;
        const uint8_t ch = uint8_t(e.channel & 15);
        if (e.kind == PluginEvent::Kind::ChannelBend) {
          const int v = std::clamp(int(std::lround((e.value + 1.0) * 8192.0)), 0, 16383);
          ce.midi.data[0] = uint8_t(0xE0 | ch);
          ce.midi.data[1] = uint8_t(v & 0x7F);
          ce.midi.data[2] = uint8_t(v >> 7);
        } else if (e.kind == PluginEvent::Kind::ChannelPressure) {
          ce.midi.data[0] = uint8_t(0xD0 | ch);
          ce.midi.data[1] = uint8_t(std::clamp(int(std::lround(e.value * 127.0)), 0, 127));
        } else {
          ce.midi.data[0] = uint8_t(0xB0 | ch);
          ce.midi.data[1] = uint8_t(e.key & 0x7F);
          ce.midi.data[2] = uint8_t(std::clamp(int(std::lround(e.value * 127.0)), 0, 127));
        }
        m.pushEvent(ce);
        break;
      }
      case PluginEvent::Kind::Param:
        m.pushParamValue(t, e.paramId, std::clamp(e.value, 0.0, 1.0));
        break;
    }
  }

  clap_event_transport_t& tr = m.transport;
  tr.header = {sizeof(clap_event_transport_t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
  tr.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE | CLAP_TRANSPORT_HAS_SECONDS_TIMELINE |
             CLAP_TRANSPORT_HAS_TIME_SIGNATURE;
  if (b.transport.playing) tr.flags |= CLAP_TRANSPORT_IS_PLAYING;
  auto beats = [](double q) { return clap_beattime(std::llround(q * double(CLAP_BEATTIME_FACTOR))); };
  auto secs = [](double s) { return clap_sectime(std::llround(s * double(CLAP_SECTIME_FACTOR))); };
  tr.song_pos_beats = beats(b.transport.ppqPos);
  // SW.1 (review SW-B-02): the same song position VST3 gets as projectTimeSamples, the bar and the loop.
  tr.song_pos_seconds = secs(double(b.transport.samplePos) / m.sampleRate);
  tr.bar_start = beats(b.transport.barStartPpq);
  if (b.transport.loopActive) {
    tr.flags |= CLAP_TRANSPORT_IS_LOOP_ACTIVE;
    tr.loop_start_beats = beats(b.transport.loopStartPpq);
    tr.loop_end_beats = beats(b.transport.loopEndPpq);
    tr.loop_start_seconds = secs(double(b.transport.loopStartSample) / m.sampleRate);
    tr.loop_end_seconds = secs(double(b.transport.loopEndSample) / m.sampleRate);
  }
  tr.tempo = b.transport.tempo;
  tr.tsig_num = uint16_t(b.transport.timeSigNum);
  tr.tsig_denom = uint16_t(b.transport.timeSigDen);

  clap_process_t proc{};
  proc.steady_time = m.steadyTime;
  proc.frames_count = b.frames;
  proc.transport = &tr;
  proc.audio_inputs = m.inBufs.empty() ? nullptr : m.inBufs.data();
  proc.audio_outputs = m.outBufs.empty() ? nullptr : m.outBufs.data();
  proc.audio_inputs_count = uint32_t(m.inBufs.size());
  proc.audio_outputs_count = uint32_t(m.outBufs.size());
  proc.in_events = &m.inEvents;
  proc.out_events = &m.outEvents;

  clap_process_status st;
  {
    detail::PluginCallGuard guard;
    bool running = m.processing.load(std::memory_order_relaxed);
    if (!running) {
      running = m.plugin->start_processing(m.plugin);
      m.processing.store(running, std::memory_order_release);
    }
    st = running ? m.plugin->process(m.plugin, &proc) : CLAP_PROCESS_ERROR;
  }
  // Output channels the plugin does not have: a mono plugin's one in both, else silence.
  fillOutputs(b.out, b.outChannels, m.mainOut >= 0 ? m.outPtrs[size_t(m.mainOut)].size() : 0, b.frames);
  m.steadyTime += b.frames;
  if (st == CLAP_PROCESS_ERROR) {
    clearOut();
    return ProcessStatus::Error;
  }
  return st == CLAP_PROCESS_SLEEP ? ProcessStatus::Sleep : ProcessStatus::Ok;
}

Result<std::vector<uint8_t>> ClapInstance::saveState() {
  Impl& m = *impl_;
  std::vector<uint8_t> blob;
  putU32(blob, kStateMagic);
  if (!m.state) return blob;
  clap_ostream_t os{&blob, [](const clap_ostream_t* s, const void* buf, uint64_t n) -> int64_t {
                      auto* v = static_cast<std::vector<uint8_t>*>(s->ctx);
                      const auto* p = static_cast<const uint8_t*>(buf);
                      v->insert(v->end(), p, p + n);
                      return int64_t(n);
                    }};
  if (!m.state->save(m.plugin, &os)) return Error{ErrorCode::Device, "CLAP: state.save failed"};
  return blob;
}

Status ClapInstance::loadState(std::span<const uint8_t> blob) {
  Impl& m = *impl_;
  if (blob.size() < 4 || (uint32_t(blob[0]) | uint32_t(blob[1]) << 8 | uint32_t(blob[2]) << 16 |
                          uint32_t(blob[3]) << 24) != kStateMagic)
    return Error{ErrorCode::Parse, "CLAP: not a pqdaw CLAP state"};
  if (!m.state) return Ok{};
  struct Reader {
    std::span<const uint8_t> data;
    size_t at = 0;
  } rd{blob.subspan(4)};
  clap_istream_t is{&rd, [](const clap_istream_t* s, void* buf, uint64_t n) -> int64_t {
                      auto* r = static_cast<Reader*>(s->ctx);
                      const size_t k = size_t(std::min<uint64_t>(n, r->data.size() - r->at));
                      std::memcpy(buf, r->data.data() + r->at, k);
                      r->at += k;
                      return int64_t(k);
                    }};
  if (!m.state->load(m.plugin, &is)) return Error{ErrorCode::Device, "CLAP: state.load failed"};
  return Ok{};
}

uint32_t ClapInstance::paramCount() { return impl_->params ? impl_->params->count(impl_->plugin) : 0; }

Result<ParamInfo> ClapInstance::paramInfo(uint32_t index) {
  clap_param_info_t info{};
  if (!impl_->params || !impl_->params->get_info(impl_->plugin, index, &info))
    return Error{ErrorCode::NotFound, "CLAP: no parameter at that index"};
  ParamInfo out;
  out.id = info.id;
  out.name = info.name;
  out.minValue = info.min_value;
  out.maxValue = info.max_value;
  out.defaultValue = info.max_value > info.min_value ? (info.default_value - info.min_value) / (info.max_value - info.min_value) : 0;
  if (info.flags & CLAP_PARAM_IS_STEPPED) out.steps = int32_t(std::lround(info.max_value - info.min_value));
  if (info.flags & CLAP_PARAM_IS_AUTOMATABLE) out.flags |= ParamInfo::Automatable;
  if (info.flags & CLAP_PARAM_IS_HIDDEN) out.flags |= ParamInfo::Hidden;
  if (info.flags & CLAP_PARAM_IS_READONLY) out.flags |= ParamInfo::ReadOnly;
  if (info.flags & CLAP_PARAM_IS_BYPASS) out.flags |= ParamInfo::Bypass;
  return out;
}

double ClapInstance::getParam(uint32_t id) {
  Impl& m = *impl_;
  double v = 0;
  if (!m.params || !m.params->get_value(m.plugin, id, &v)) return 0;
  return m.toNorm(m.findParam(id), v);
}

std::string ClapInstance::paramText(uint32_t id, double v) {  // BR.S
  Impl& m = *impl_;
  const ParamEntry* p = m.findParam(id);
  if (!m.params || !m.params->value_to_text || p == nullptr) return {};
  char buf[256] = {};
  if (!m.params->value_to_text(m.plugin, id, m.toPlain(p, v), buf, sizeof buf)) return {};
  buf[sizeof buf - 1] = 0;
  return buf;
}

std::string ClapInstance::paramName(uint32_t id) {  // BR.S
  const ParamEntry* p = impl_->findParam(id);
  return p != nullptr ? p->name : std::string();
}

void ClapInstance::setParam(uint32_t id, double v) {
  Impl& m = *impl_;
  v = std::clamp(v, 0.0, 1.0);
  if (m.active) {
    if (!m.pending.tryPush({id, v})) m.dropped.fetch_add(1, std::memory_order_relaxed);
    return;
  }
  // Inactive: flush on the main thread now.
  if (!m.params) return;
  if (m.events.empty()) m.events.assign(16, ClapEvent{});
  m.eventCount = 0;
  m.pushParamValue(0, id, v);
  m.params->flush(m.plugin, &m.inEvents, &m.outEvents);
  m.eventCount = 0;
}

uint32_t ClapInstance::latency() {
  return impl_->latencyExt && impl_->active ? impl_->latencyExt->get(impl_->plugin) : 0;
}
uint32_t ClapInstance::tail() {
  if (!impl_->tailExt) return 0;
  const uint32_t t = impl_->tailExt->get(impl_->plugin);
  return t == UINT32_MAX ? kInfiniteTail : t;
}

void ClapInstance::pump(uint32_t flags) {
  Impl& m = *impl_;
  if (flags & request::kCallback) m.plugin->on_main_thread(m.plugin);
  if ((flags & request::kParamFlush) && !m.active && m.params) {
    m.eventCount = 0;
    m.params->flush(m.plugin, &m.inEvents, &m.outEvents);
  }
  if (m.timer && !m.timers.empty()) {
    const auto now = std::chrono::steady_clock::now();
    for (size_t i = 0; i < m.timers.size(); ++i) {  // on_timer may (un)register timers: index, not iterator
      if (m.timers[i].next > now) continue;
      m.timers[i].next = now + std::chrono::milliseconds(m.timers[i].periodMs);
      m.timer->on_timer(m.plugin, m.timers[i].id);
    }
  }
}

bool ClapInstance::hasEditor() { return impl_->gui && impl_->gui->is_api_supported(impl_->plugin, CLAP_WINDOW_API_WIN32, false); }

Status ClapInstance::openEditor(void* parent) {
  Impl& m = *impl_;
  if (m.guiCreated) return Ok{};
  if (!hasEditor()) return Error{ErrorCode::Unsupported, "CLAP: no embeddable win32 editor"};
  if (!m.gui->create(m.plugin, CLAP_WINDOW_API_WIN32, false)) return Error{ErrorCode::Device, "CLAP: gui.create failed"};
  clap_window_t w{};
  w.api = CLAP_WINDOW_API_WIN32;
  w.win32 = parent;
  if (!m.gui->set_parent(m.plugin, &w)) {
    m.gui->destroy(m.plugin);
    return Error{ErrorCode::Device, "CLAP: gui.set_parent failed"};
  }
  m.gui->show(m.plugin);
  m.guiCreated = true;
  return Ok{};
}

void ClapInstance::closeEditor() {
  Impl& m = *impl_;
  if (!m.guiCreated) return;
  m.gui->hide(m.plugin);
  m.gui->destroy(m.plugin);
  m.guiCreated = false;
}

bool ClapInstance::editorOpen() const noexcept { return impl_->guiCreated; }

void ClapInstance::abandonEditor() noexcept {  // (gui.destroy never called: leaked; its module pinned, as VST3's)
  if (!impl_->guiCreated) return;
  HMODULE pin = nullptr;
  (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(reinterpret_cast<const void*>(impl_->gui->create)), &pin);
  impl_->guiCreated = false;
}

EditorSize ClapInstance::editorSize() {
  uint32_t w = 0, h = 0;
  if (!impl_->guiCreated || !impl_->gui->get_size(impl_->plugin, &w, &h)) return {};
  return {w, h};
}

bool ClapInstance::editorCanResize() { return impl_->guiCreated && impl_->gui->can_resize(impl_->plugin); }

bool ClapInstance::setEditorScale(double scale) {
  Impl& m = *impl_;
  return m.guiCreated && m.gui->set_scale(m.plugin, scale);
}

EditorSize ClapInstance::setEditorSize(uint32_t w, uint32_t h) {
  Impl& m = *impl_;
  if (!m.guiCreated) return {};
  if (m.gui->can_resize(m.plugin)) {
    m.gui->adjust_size(m.plugin, &w, &h);
    m.gui->set_size(m.plugin, w, h);
  }
  return editorSize();
}

}  // namespace pq::plugins
