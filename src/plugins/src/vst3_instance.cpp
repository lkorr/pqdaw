// VST3 hosting (VP.3): Module + PlugProvider from public.sdk hosting, our own fixed-capacity IEventList /
// IParameterChanges (no allocation on the process path), IComponentHandler(2) and IPlugFrame per instance.

#include "vst3_instance.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <map>
#include <mutex>

#include "call_guard.h"
#include "mono_bus.h"
#include "pq/core/mpsc_queue.h"
#include "pq/core/rt_scope.h"
#include "win_util.h"

#include "base/source/fobject.h"
#include "pluginterfaces/base/funknownimpl.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/gui/iplugview.h"
#include "pluginterfaces/gui/iplugviewcontentscalesupport.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstcomponent.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstnoteexpression.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/vstspeaker.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "public.sdk/source/vst/utility/stringconvert.h"

namespace pq::plugins {

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

// ---- the process's host context and loaded modules -------------------------------------------------------------------

std::mutex gModulesMutex;  // main thread (and the scanner child); guards the two below
HostApplication* gHostApp = nullptr;
std::map<std::string, std::weak_ptr<VST3::Hosting::Module>> gModules;

Result<VST3::Hosting::Module::Ptr> loadModule(const std::string& path) {
  if (Status ole = detail::enterPluginApartment(); !ole) return std::move(ole).error();
  std::lock_guard lock(gModulesMutex);
  if (!gHostApp) {
    gHostApp = new HostApplication();  // lives for the process: plugins may keep their host context
    PluginContextFactory::instance().setPluginContext(gHostApp);
  }
  if (auto it = gModules.find(path); it != gModules.end())
    if (auto m = it->second.lock()) return m;
  std::string err;
  auto m = VST3::Hosting::Module::create(path, err);
  if (!m) return Error{ErrorCode::Io, "VST3: cannot load " + path + (err.empty() ? "" : ": " + err)};
  gModules[path] = m;
  return m;
}

std::string toUtf8(const char16* s) { return Steinberg::Vst::StringConvert::convert(s); }

// ---- fixed-capacity process-path interfaces --------------------------------------------------------------------------

class EventListImpl final : public U::ImplementsNonDestroyable<U::Directly<IEventList>> {
public:
  void reserve(uint32_t n) { events_.assign(n, Event{}); count_ = 0; }
  void clear() noexcept { count_ = 0; }
  bool push(const Event& e) noexcept {  // RT-safe
    if (count_ >= events_.size()) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    events_[count_++] = e;
    return true;
  }
  uint32_t count() const noexcept { return count_; }
  uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

  int32 PLUGIN_API getEventCount() override { return int32(count_); }
  tresult PLUGIN_API getEvent(int32 index, Event& e) override {
    RtScope rt;  // our code, called from inside the plugin's process
    if (index < 0 || uint32_t(index) >= count_) return kInvalidArgument;
    e = events_[uint32_t(index)];
    return kResultOk;
  }
  tresult PLUGIN_API addEvent(Event& e) override {
    RtScope rt;
    return push(e) ? kResultOk : kOutOfMemory;
  }

private:
  std::vector<Event> events_;
  uint32_t count_ = 0;
  std::atomic<uint64_t> dropped_{0};  // VP.13a (review L3): read on the main thread
};

// `kPoints` a block; `kNewest`: when they are used up the last one gives way to a newer one, else the newer one is refused.
template <uint32_t kPoints, bool kNewest>
class ParamQueueImpl final : public U::ImplementsNonDestroyable<U::Directly<IParamValueQueue>> {
public:
  ParamID id = 0;
  uint32_t count = 0;
  int32 offsets[kPoints] = {};
  ParamValue values[kPoints] = {};

  ParamID PLUGIN_API getParameterId() override { return id; }
  int32 PLUGIN_API getPointCount() override { return int32(count); }
  tresult PLUGIN_API getPoint(int32 index, int32& sampleOffset, ParamValue& value) override {
    RtScope rt;
    if (index < 0 || uint32_t(index) >= count) return kInvalidArgument;
    sampleOffset = offsets[index];
    value = values[index];
    return kResultOk;
  }
  tresult PLUGIN_API addPoint(int32 sampleOffset, ParamValue value, int32& index) override {
    RtScope rt;
    return add(sampleOffset, value, index) ? kResultOk : kOutOfMemory;
  }
  bool add(int32 offset, ParamValue value, int32& index) noexcept {
    // A point at the same offset as the last replaces it (points must be ascending).
    if (count > 0 && offsets[count - 1] == offset) {
      values[count - 1] = value;
      index = int32(count - 1);
      return true;
    }
    if (count >= kPoints) {
      if constexpr (kNewest) --count;
      else return false;
    }
    offsets[count] = offset;
    values[count] = value;
    index = int32(count++);
    return true;
  }
};

template <uint32_t kPoints, bool kNewest>
class ParamChangesImpl final : public U::ImplementsNonDestroyable<U::Directly<IParameterChanges>> {
public:
  using Queue = ParamQueueImpl<kPoints, kNewest>;
  void reserve(uint32_t n) { queues_ = std::make_unique<Queue[]>(n); cap_ = n; used_ = 0; }
  void clear() noexcept { used_ = 0; }
  uint32_t used() const noexcept { return used_; }
  Queue& queue(uint32_t i) noexcept { return queues_[i]; }
  uint64_t dropped() const noexcept { return dropped_.load(std::memory_order_relaxed); }

  bool addPoint(ParamID id, int32 offset, ParamValue v) noexcept {  // RT-safe
    int32 qi = 0, pi = 0;
    Queue* q = find(id, qi);
    if (!q || !q->add(offset, v, pi)) {
      dropped_.fetch_add(1, std::memory_order_relaxed);
      return false;
    }
    return true;
  }

  int32 PLUGIN_API getParameterCount() override { return int32(used_); }
  IParamValueQueue* PLUGIN_API getParameterData(int32 index) override {
    RtScope rt;
    return index >= 0 && uint32_t(index) < used_ ? &queues_[index] : nullptr;
  }
  IParamValueQueue* PLUGIN_API addParameterData(const ParamID& id, int32& index) override {
    RtScope rt;
    return find(id, index);
  }

private:
  Queue* find(ParamID id, int32& index) noexcept {
    for (uint32_t i = 0; i < used_; ++i)
      if (queues_[i].id == id) { index = int32(i); return &queues_[i]; }
    if (used_ >= cap_) return nullptr;
    Queue& q = queues_[used_];
    q.id = id;
    q.count = 0;
    index = int32(used_++);
    return &q;
  }
  std::unique_ptr<Queue[]> queues_;
  uint32_t cap_ = 0, used_ = 0;
  std::atomic<uint64_t> dropped_{0};  // VP.13a (review L3)
};

class ComponentHandlerImpl final
    : public U::ImplementsNonDestroyable<U::Directly<IComponentHandler, IComponentHandler2>> {
public:
  explicit ComponentHandlerImpl(HostRequests& r) : req_(r) {}
  tresult PLUGIN_API beginEdit(ParamID id) override {
    req_.pushEdit({ParamEdit::Kind::Begin, id, 0});
    return kResultOk;
  }
  tresult PLUGIN_API performEdit(ParamID id, ParamValue v) override {
    req_.pushEdit({ParamEdit::Kind::Value, id, v});
    return kResultOk;
  }
  tresult PLUGIN_API endEdit(ParamID id) override {
    req_.pushEdit({ParamEdit::Kind::End, id, 0});
    return kResultOk;
  }
  tresult PLUGIN_API restartComponent(int32 flags) override {
    uint32_t f = 0;
    if (flags & kLatencyChanged) f |= request::kLatencyChanged;
    if (flags & (kParamValuesChanged | kParamTitlesChanged)) f |= request::kParamsChanged;
    if (flags & kParamTitlesChanged) f |= request::kParamInfoChanged;  // BR.S (audit finding 19): the names are read again
    if (flags & (kReloadComponent | kIoChanged)) f |= request::kRestart;
    if (flags & kNoteExpressionChanged) f |= request::kParamsChanged;
    if (f) req_.raise(f);
    return kResultOk;
  }
  tresult PLUGIN_API setDirty(TBool state) override {
    if (state) req_.raise(request::kStateDirty);
    return kResultOk;
  }
  tresult PLUGIN_API requestOpenEditor(FIDString) override { return kNotImplemented; }
  tresult PLUGIN_API startGroupEdit() override { return kResultOk; }
  tresult PLUGIN_API finishGroupEdit() override { return kResultOk; }

private:
  HostRequests& req_;
};

class PlugFrameImpl final : public U::ImplementsNonDestroyable<U::Directly<IPlugFrame>> {
public:
  explicit PlugFrameImpl(HostRequests& r) : req_(r) {}
  tresult PLUGIN_API resizeView(IPlugView* view, ViewRect* r) override {
    if (!view || !r) return kInvalidArgument;
    if (detached_) return kResultFalse;  // PB.6: its editor was abandoned (the instance may be gone)
    const uint32_t w = uint32_t(std::max(0, r->getWidth())), h = uint32_t(std::max(0, r->getHeight()));
    // PB.6: no resize feedback: a request made from inside the onSize this answers with (an editor that asks again
    // from onSize, with another size) is recorded, not answered with another onSize (that recursed without end).
    if (inOnSize_ == 0) {
      ++inOnSize_;
      view->onSize(r);  // the host window follows at the pump (VP.6)
      --inOnSize_;
    }
    req_.raiseGuiResize(w, h);
    return kResultTrue;
  }

  void detach() noexcept { detached_ = true; }

private:
  HostRequests& req_;
  int inOnSize_ = 0;
  bool detached_ = false;
};

std::string uidHex(const VST3::UID& id) {
  return vst3UidHex(reinterpret_cast<const uint8_t*>(id.data()));
}

// IBStream over a span we read state from (no copy).
Result<std::vector<uint8_t>> streamBytes(MemoryStream& s) {
  const auto n = size_t(s.getSize());
  // MemoryStream::getSize is the allocation; tell() is the written length.
  int64 pos = 0;
  s.tell(&pos);
  std::vector<uint8_t> out(static_cast<size_t>(pos));
  if (pos > 0) std::memcpy(out.data(), s.getData(), size_t(pos));
  (void)n;
  return out;
}

void putU32(std::vector<uint8_t>& b, uint32_t v) {
  for (int i = 0; i < 4; ++i) b.push_back(uint8_t(v >> (8 * i)));
}
bool getU32(std::span<const uint8_t> b, size_t& at, uint32_t& v) {
  if (at + 4 > b.size()) return false;
  v = uint32_t(b[at]) | uint32_t(b[at + 1]) << 8 | uint32_t(b[at + 2]) << 16 | uint32_t(b[at + 3]) << 24;
  at += 4;
  return true;
}

constexpr uint32_t kStateMagic = 0x33565150;  // "PQV3"
constexpr ParamID kNoParam = 0xFFFFFFFFu;
constexpr int kMidiSlots = 130;  // CC 0 … 127, 128 aftertouch, 129 pitch bend

}  // namespace

// ---- the instance --------------------------------------------------------------------------------------------------

struct Vst3Instance::Impl {
  explicit Impl(HostRequests& r) : requests(r), handler(r), frame(new PlugFrameImpl(r)), pending(1024) {}

  HostRequests& requests;
  VST3::Hosting::Module::Ptr module;
  IPtr<PlugProvider> provider;
  IPtr<IComponent> component;
  IPtr<IAudioProcessor> processor;
  IPtr<IEditController> controller;
  bool singleComponent = false;
  ComponentHandlerImpl handler;
  // (on the heap: an abandoned editor keeps its frame, detached, PB.6)
  std::unique_ptr<PlugFrameImpl> frame;
  IPtr<IPlugView> view;
  int8_t hasEditor = -1;  // VP.6b: asked once (createView builds the whole editor in some plugins); -1 not yet
  // BR.S (audit finding 7): the view hasEditor created to ask, kept for the openEditor that follows (createView is the
  // slow call: Pigments 3 s; it used to run twice for a first open). Never attached; released with the instance.
  IPtr<IPlugView> probed;
  // BR.S: id -> (title, units), read once from the controller (paramName / paramText), again after forgetParamInfo.
  struct InfoEntry {
    uint32_t id = 0;
    std::string title, units;
  };
  std::vector<InfoEntry> info;  // sorted by id
  bool infoRead = false;
  const InfoEntry* infoOf(uint32_t id) {
    if (!infoRead) {
      infoRead = true;
      info.clear();
      const int32 n = controller ? controller->getParameterCount() : 0;
      info.reserve(static_cast<size_t>(std::max<int32>(0, n)));
      for (int32 i = 0; i < n; ++i) {
        ParameterInfo pi{};
        if (controller->getParameterInfo(i, pi) == kResultOk) info.push_back({pi.id, toUtf8(pi.title), toUtf8(pi.units)});
      }
      std::sort(info.begin(), info.end(), [](const InfoEntry& a, const InfoEntry& b) { return a.id < b.id; });
    }
    const auto it = std::lower_bound(info.begin(), info.end(), id, [](const InfoEntry& e, uint32_t v) { return e.id < v; });
    return it != info.end() && it->id == id ? &*it : nullptr;
  }

  // Buses (counts from getBusInfo).
  struct Bus {
    int32 channels = 0;
    BusType type = kMain;
  };
  std::vector<Bus> inBuses, outBuses;
  int32 mainIn = -1, sideIn = -1, mainOut = -1;
  int32 eventIns = 0;

  // RT tables (activate).
  bool active = false;
  uint32_t maxBlock = 0;
  double sampleRate = 48000;
  std::vector<AudioBusBuffers> inBufs, outBufs;
  std::vector<std::vector<float*>> inPtrs, outPtrs;  // per bus channel pointers
  std::vector<float> silence;                          // maxBlock zeros (inputs we do not have)
  std::vector<float> monoIn, monoSide;                 // maxBlock: what a one-channel input hears (mono_bus.h)
  std::vector<std::vector<float>> scratch;             // output channels we do not deliver
  std::vector<float*> mainOutScratch;                  // the main output bus's scratch channels
  EventListImpl inEvents, outEvents;
  ParamChangesImpl<kMaxPointsPerParam, false> inParams;
  // OPT I6: of what the plugin reports only each param's last value is taken (process): a few points are enough. At
  // kMaxPointsPerParam the queues were 200 KB an instance, for nothing.
  ParamChangesImpl<4, true> outParams;
  ProcessContext context{};
  ProcessData data;
  std::vector<ParamID> midiMap;  // [channel * kMidiSlots + slot]
  // MIDI controller → parameter map (bend, aftertouch, CC), read once: IMidiMapping is a controller call.
  void readMidiMap() {
    midiMap.clear();
    auto mm = U::cast<IMidiMapping>(controller);
    if (!mm) return;
    midiMap.assign(size_t(16) * kMidiSlots, kNoParam);
    for (int16 ch = 0; ch < 16; ++ch)
      for (int slot = 0; slot < kMidiSlots; ++slot) {
        ParamID id = kNoParam;
        if (mm->getMidiControllerAssignment(0, ch, CtrlNumber(slot), id) == kResultTrue)
          midiMap[size_t(ch) * kMidiSlots + size_t(slot)] = id;
      }
  }

  struct PendingParam {
    uint32_t id = 0;
    double value = 0;
  };
  MpscQueue<PendingParam> pending;  // setParam → the next block
  std::atomic<uint64_t> droppedPending{0};  // main thread; read anywhere (VP.13a, review L3)

  void readBuses();  // VP.13a (review L5): create, rescanBuses

  ParamID midiParam(int channel, int slot) const noexcept {
    if (midiMap.empty() || channel < 0 || channel > 15) return kNoParam;
    return midiMap[size_t(channel) * kMidiSlots + size_t(slot)];
  }
};

Vst3Instance::Vst3Instance(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Vst3Instance::~Vst3Instance() {
  if (!impl_) return;
  closeEditor();
  impl_->probed = nullptr;  // BR.S: a view made to ask for the editor and never opened
  deactivate();
  if (impl_->controller) impl_->controller->setComponentHandler(nullptr);
  impl_->processor.reset();
  impl_->component.reset();
  impl_->controller.reset();
  impl_->provider.reset();  // terminates and disconnects the plugin
  impl_->module.reset();
}

Result<std::vector<Vst3ClassEntry>> listVst3Classes(const std::string& path) {
  auto m = loadModule(path);
  if (!m) return std::move(m).error();
  std::vector<Vst3ClassEntry> out;
  for (const auto& ci : (*m)->getFactory().classInfos()) {
    if (ci.category() != kVstAudioEffectClass) continue;
    out.push_back({uidHex(ci.ID()), ci.name(), ci.vendor(), ci.version(), ci.subCategoriesString()});
  }
  return out;
}

Result<std::unique_ptr<Vst3Instance>> Vst3Instance::create(const std::string& path, const std::string& uid,
                                                           HostRequests& requests) {
  auto m = loadModule(path);
  if (!m) return std::move(m).error();
  auto impl = std::make_unique<Impl>(requests);
  impl->module = *m;
  const auto& factory = impl->module->getFactory();
  const VST3::Hosting::ClassInfo* found = nullptr;
  const auto infos = factory.classInfos();
  for (const auto& ci : infos)
    if (ci.category() == kVstAudioEffectClass && uidHex(ci.ID()) == uid) { found = &ci; break; }
  if (!found) return Error{ErrorCode::NotFound, "VST3: no class " + uid + " in " + path};
  impl->provider = owned(new PlugProvider(factory, *found, true));
  if (!impl->provider->initialize())
    return Error{ErrorCode::Device, "VST3: " + found->name() + " failed to initialise"};
  impl->component = impl->provider->getComponentPtr();
  impl->controller = impl->provider->getControllerPtr();
  if (!impl->component) return Error{ErrorCode::Device, "VST3: " + found->name() + " has no component"};
  impl->processor = U::cast<IAudioProcessor>(impl->component);
  if (!impl->processor) return Error{ErrorCode::Unsupported, "VST3: " + found->name() + " is not an audio processor"};
  impl->singleComponent = U::cast<IEditController>(impl->component) != nullptr;
  if (impl->controller) impl->controller->setComponentHandler(&impl->handler);
  impl->readBuses();
  return std::unique_ptr<Vst3Instance>(new Vst3Instance(std::move(impl)));
}

void Vst3Instance::Impl::readBuses() {
  inBuses.clear();
  outBuses.clear();
  mainIn = sideIn = mainOut = -1;
  for (int dir = 0; dir < 2; ++dir) {
    const auto d = dir == 0 ? kInput : kOutput;
    auto& buses = dir == 0 ? inBuses : outBuses;
    const int32 n = component->getBusCount(kAudio, d);
    for (int32 i = 0; i < n; ++i) {
      BusInfo bi{};
      if (component->getBusInfo(kAudio, d, i, bi) != kResultOk) bi.channelCount = 0;
      buses.push_back({bi.channelCount, BusType(bi.busType)});
    }
  }
  for (int32 i = 0; i < int32(inBuses.size()); ++i) {
    if (inBuses[size_t(i)].type == kMain && mainIn < 0) mainIn = i;
    else if (inBuses[size_t(i)].type == kAux && sideIn < 0) sideIn = i;
  }
  for (int32 i = 0; i < int32(outBuses.size()); ++i)
    if (outBuses[size_t(i)].type == kMain && mainOut < 0) mainOut = i;
  if (mainOut < 0 && !outBuses.empty()) mainOut = 0;
  eventIns = component->getBusCount(kEvent, kInput);
}

void Vst3Instance::rescanBuses() {
  if (!impl_->active) impl_->readBuses();
}

void Vst3Instance::describeInto(PluginDescriptor& d) {
  Impl& m = *impl_;
  d.mainIn = m.mainIn >= 0 ? uint32_t(m.inBuses[size_t(m.mainIn)].channels) : 0;
  d.sidechainIn = m.sideIn >= 0 ? uint32_t(m.inBuses[size_t(m.sideIn)].channels) : 0;
  d.mainOut = m.mainOut >= 0 ? uint32_t(m.outBuses[size_t(m.mainOut)].channels) : 0;
  d.noteIn = uint32_t(std::max(0, m.eventIns));
  d.noteExpressionTuning = false;
  if (auto nec = U::cast<INoteExpressionController>(m.controller)) {
    const int32 n = nec->getNoteExpressionCount(0, 0);
    for (int32 i = 0; i < n; ++i) {
      NoteExpressionTypeInfo info{};
      if (nec->getNoteExpressionInfo(0, 0, i, info) == kResultOk && info.typeId == kTuningTypeID)
        d.noteExpressionTuning = true;
    }
  }
}

Status Vst3Instance::activate(double sampleRate, uint32_t maxBlockFrames, bool offline) {
  Impl& m = *impl_;
  if (m.active) deactivate();
  // AQ.13: a main input or output that starts with one channel is asked for two, the host's signals being stereo. A plugin
  // that refuses keeps its own (the counts are read again below): mono_bus.h then.
  const auto mono = [](const std::vector<Impl::Bus>& buses, int32 i) { return i >= 0 && buses[size_t(i)].channels == 1; };
  if (mono(m.inBuses, m.mainIn) || mono(m.outBuses, m.mainOut)) {
    std::vector<SpeakerArrangement> ins(m.inBuses.size(), SpeakerArr::kEmpty), outs(m.outBuses.size(), SpeakerArr::kEmpty);
    for (size_t i = 0; i < ins.size(); ++i) (void)m.processor->getBusArrangement(kInput, int32(i), ins[i]);
    for (size_t i = 0; i < outs.size(); ++i) (void)m.processor->getBusArrangement(kOutput, int32(i), outs[i]);
    if (mono(m.inBuses, m.mainIn)) ins[size_t(m.mainIn)] = SpeakerArr::kStereo;
    if (mono(m.outBuses, m.mainOut)) outs[size_t(m.mainOut)] = SpeakerArr::kStereo;
    (void)m.processor->setBusArrangements(ins.data(), int32(ins.size()), outs.data(), int32(outs.size()));
  }
  ProcessSetup setup{offline ? kOffline : kRealtime, kSample32, int32(maxBlockFrames), sampleRate};
  if (m.processor->canProcessSampleSize(kSample32) != kResultTrue)
    return Error{ErrorCode::Unsupported, "VST3: no 32-bit float processing"};
  if (m.processor->setupProcessing(setup) != kResultOk)
    return Error{ErrorCode::Device, "VST3: setupProcessing failed"};
  for (int32 i = 0; i < int32(m.inBuses.size()); ++i)
    m.component->activateBus(kAudio, kInput, i, i == m.mainIn || i == m.sideIn);
  for (int32 i = 0; i < int32(m.outBuses.size()); ++i) m.component->activateBus(kAudio, kOutput, i, i == m.mainOut);
  if (m.eventIns > 0) m.component->activateBus(kEvent, kInput, 0, true);
  // Channel counts may have changed with the arrangement: read them again.
  for (int dir = 0; dir < 2; ++dir) {
    auto& buses = dir == 0 ? m.inBuses : m.outBuses;
    for (int32 i = 0; i < int32(buses.size()); ++i) {
      BusInfo bi{};
      if (m.component->getBusInfo(kAudio, dir == 0 ? kInput : kOutput, i, bi) == kResultOk)
        buses[size_t(i)].channels = bi.channelCount;
    }
  }

  m.maxBlock = maxBlockFrames;
  m.sampleRate = sampleRate;
  m.silence.assign(maxBlockFrames, 0.0f);
  m.monoIn.assign(maxBlockFrames, 0.0f);
  m.monoSide.assign(maxBlockFrames, 0.0f);
  size_t outChannels = 0;
  for (const auto& b : m.outBuses) outChannels += size_t(std::max(0, b.channels));
  m.scratch.assign(outChannels, std::vector<float>(maxBlockFrames, 0.0f));
  m.inBufs.assign(m.inBuses.size(), AudioBusBuffers{});
  m.outBufs.assign(m.outBuses.size(), AudioBusBuffers{});
  m.inPtrs.assign(m.inBuses.size(), {});
  m.outPtrs.assign(m.outBuses.size(), {});
  size_t s = 0;
  for (size_t i = 0; i < m.inBuses.size(); ++i) {
    m.inPtrs[i].assign(size_t(std::max(0, m.inBuses[i].channels)), m.silence.data());
    m.inBufs[i].numChannels = int32(m.inPtrs[i].size());
    m.inBufs[i].channelBuffers32 = m.inPtrs[i].data();
  }
  for (size_t i = 0; i < m.outBuses.size(); ++i) {
    m.outPtrs[i].resize(size_t(std::max(0, m.outBuses[i].channels)));
    for (auto& p : m.outPtrs[i]) p = m.scratch[s++].data();
    if (int32(i) == m.mainOut) m.mainOutScratch = m.outPtrs[i];
    m.outBufs[i].numChannels = int32(m.outPtrs[i].size());
    m.outBufs[i].channelBuffers32 = m.outPtrs[i].data();
  }
  m.inEvents.reserve(kMaxEventsPerBlock);
  m.outEvents.reserve(kMaxEventsPerBlock);
  m.inParams.reserve(kMaxParamQueuesPerBlock);
  m.outParams.reserve(kMaxParamQueuesPerBlock);

  m.readMidiMap();

  m.data = ProcessData{};
  m.data.processMode = offline ? kOffline : kRealtime;  // VP.4: an offline render
  m.data.symbolicSampleSize = kSample32;
  m.data.numInputs = int32(m.inBufs.size());
  m.data.numOutputs = int32(m.outBufs.size());
  m.data.inputs = m.inBufs.empty() ? nullptr : m.inBufs.data();
  m.data.outputs = m.outBufs.empty() ? nullptr : m.outBufs.data();
  m.data.inputParameterChanges = &m.inParams;
  m.data.outputParameterChanges = &m.outParams;
  m.data.inputEvents = &m.inEvents;
  m.data.outputEvents = &m.outEvents;
  m.data.processContext = &m.context;
  m.context = ProcessContext{};
  m.context.sampleRate = sampleRate;

  if (m.component->setActive(true) != kResultOk) return Error{ErrorCode::Device, "VST3: setActive failed"};
  m.processor->setProcessing(true);  // kNotImplemented is allowed
  m.active = true;
  return Ok{};
}

void Vst3Instance::deactivate() {
  Impl& m = *impl_;
  if (!m.active) return;
  m.processor->setProcessing(false);
  m.component->setActive(false);
  m.active = false;
}

uint64_t Vst3Instance::droppedEvents() const noexcept {
  return impl_->inEvents.dropped() + impl_->inParams.dropped() + impl_->droppedPending.load(std::memory_order_relaxed);
}
bool Vst3Instance::hasPendingParams() const noexcept { return impl_->pending.ready(); }  // RT-safe

ProcessStatus Vst3Instance::process(const ProcessBlock& b) noexcept {  // RT-safe
  Impl& m = *impl_;
  const auto clearOut = [&] {
    for (uint32_t c = 0; c < b.outChannels; ++c) std::memset(b.out[c], 0, sizeof(float) * b.frames);
  };
  if (!m.active || b.frames > m.maxBlock) {
    clearOut();
    return ProcessStatus::NotActive;
  }
  // Buffers: ours where given, silence / scratch for the rest (in place allowed).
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
  if (usesSilence || m.inBuses.size() > 2) std::memset(m.silence.data(), 0, sizeof(float) * b.frames);
  if (m.mainOut >= 0) {
    auto& p = m.outPtrs[size_t(m.mainOut)];
    for (size_t c = 0; c < p.size(); ++c) p[c] = c < b.outChannels ? b.out[c] : m.mainOutScratch[c];
  }
  for (auto& bb : m.inBufs) bb.silenceFlags = 0;
  for (auto& bb : m.outBufs) bb.silenceFlags = 0;

  // Events and parameter points.
  m.inEvents.clear();
  m.outEvents.clear();
  m.inParams.clear();
  m.outParams.clear();
  Impl::PendingParam pp;
  while (m.pending.tryPop(pp)) m.inParams.addPoint(pp.id, 0, pp.value);
  for (uint32_t i = 0; i < b.eventCount; ++i) {
    const PluginEvent& e = b.events[i];
    const int32 off = int32(std::min(e.offset, b.frames ? b.frames - 1 : 0));
    Event ev{};
    ev.busIndex = 0;
    ev.sampleOffset = off;
    switch (e.kind) {
      case PluginEvent::Kind::NoteOn:
        ev.type = Event::kNoteOnEvent;
        ev.noteOn = NoteOnEvent{e.channel, e.key, 0.0f, float(e.value), 0, e.noteId};
        m.inEvents.push(ev);
        break;
      case PluginEvent::Kind::NoteOff:
        ev.type = Event::kNoteOffEvent;
        ev.noteOff = NoteOffEvent{e.channel, e.key, float(e.value), e.noteId, 0.0f};
        m.inEvents.push(ev);
        break;
      case PluginEvent::Kind::NoteExpression: {
        if (e.expr == NoteExpr::Pressure) {
          ev.type = Event::kPolyPressureEvent;
          ev.polyPressure = PolyPressureEvent{e.channel, e.key, float(e.value), e.noteId};
          m.inEvents.push(ev);
          break;
        }
        NoteExpressionTypeID t = kTuningTypeID;
        double v = e.value;
        switch (e.expr) {
          case NoteExpr::Tuning: t = kTuningTypeID; v = 0.5 + e.value / 240.0; break;
          case NoteExpr::Volume: t = kVolumeTypeID; v = std::clamp(e.value * 0.25, 0.0, 1.0); break;
          case NoteExpr::Pan: t = kPanTypeID; break;
          case NoteExpr::Brightness: t = kBrightnessTypeID; break;
          case NoteExpr::Vibrato: t = kVibratoTypeID; break;
          case NoteExpr::Expression: t = kExpressionTypeID; break;
          case NoteExpr::Pressure: break;
        }
        ev.type = Event::kNoteExpressionValueEvent;
        ev.noteExpressionValue = NoteExpressionValueEvent{t, e.noteId, std::clamp(v, 0.0, 1.0)};
        m.inEvents.push(ev);
        break;
      }
      case PluginEvent::Kind::ChannelBend:
        if (ParamID id = m.midiParam(e.channel, kPitchBend); id != kNoParam)
          m.inParams.addPoint(id, off, std::clamp((e.value + 1.0) * 0.5, 0.0, 1.0));
        break;
      case PluginEvent::Kind::ChannelPressure:
        if (ParamID id = m.midiParam(e.channel, kAfterTouch); id != kNoParam)
          m.inParams.addPoint(id, off, std::clamp(e.value, 0.0, 1.0));
        break;
      case PluginEvent::Kind::Cc:
        if (e.key >= 0 && e.key < 128)
          if (ParamID id = m.midiParam(e.channel, e.key); id != kNoParam)
            m.inParams.addPoint(id, off, std::clamp(e.value, 0.0, 1.0));
        break;
      case PluginEvent::Kind::Param:
        m.inParams.addPoint(e.paramId, off, std::clamp(e.value, 0.0, 1.0));
        break;
    }
  }

  // Transport.
  ProcessContext& c = m.context;
  c.state = ProcessContext::kTempoValid | ProcessContext::kTimeSigValid | ProcessContext::kProjectTimeMusicValid |
            ProcessContext::kBarPositionValid | ProcessContext::kContTimeValid;
  if (b.transport.playing) c.state |= ProcessContext::kPlaying;
  c.sampleRate = m.sampleRate;
  c.projectTimeSamples = b.transport.samplePos;  // SW.1: the song position (CLAP: song_pos_seconds)
  c.continousTimeSamples = b.transport.steadyPos;
  c.barPositionMusic = b.transport.barStartPpq;
  if (b.transport.loopActive) {
    c.state |= ProcessContext::kCycleActive;
    c.cycleStartMusic = b.transport.loopStartPpq;
    c.cycleEndMusic = b.transport.loopEndPpq;
  }
  c.tempo = b.transport.tempo;
  c.projectTimeMusic = b.transport.ppqPos;
  c.timeSigNumerator = b.transport.timeSigNum;
  c.timeSigDenominator = b.transport.timeSigDen;
  m.data.numSamples = int32(b.frames);

  tresult r;
  {
    detail::PluginCallGuard guard;
    r = m.processor->process(m.data);
  }
  // Processor-reported parameter values → the main thread.
  for (uint32_t i = 0; i < m.outParams.used(); ++i) {
    const auto& q = m.outParams.queue(i);
    if (q.count > 0) m.requests.pushEdit({ParamEdit::Kind::Output, q.id, q.values[q.count - 1]});
  }
  // Output channels the plugin does not have: a mono plugin's one in both, else silence.
  fillOutputs(b.out, b.outChannels, m.mainOut >= 0 ? m.outPtrs[size_t(m.mainOut)].size() : 0, b.frames);
  if (r != kResultOk) {
    clearOut();
    return ProcessStatus::Error;
  }
  return ProcessStatus::Ok;
}

Result<std::vector<uint8_t>> Vst3Instance::saveState() {
  Impl& m = *impl_;
  std::vector<uint8_t> blob;
  putU32(blob, kStateMagic);
  for (int part = 0; part < 2; ++part) {
    IPtr<MemoryStream> s = owned(new MemoryStream());
    tresult r = kResultFalse;
    if (part == 0) r = m.component->getState(s);
    else if (m.controller && !m.singleComponent) r = m.controller->getState(s);
    std::vector<uint8_t> bytes;
    if (r == kResultOk) bytes = *streamBytes(*s);
    else if (part == 0 && r != kNotImplemented) return Error{ErrorCode::Device, "VST3: getState failed"};
    putU32(blob, uint32_t(bytes.size()));
    blob.insert(blob.end(), bytes.begin(), bytes.end());
  }
  return blob;
}

Status Vst3Instance::loadState(std::span<const uint8_t> blob) {
  Impl& m = *impl_;
  size_t at = 0;
  uint32_t magic = 0, n = 0;
  if (!getU32(blob, at, magic) || magic != kStateMagic) return Error{ErrorCode::Parse, "VST3: not a pqdaw VST3 state"};
  std::span<const uint8_t> parts[2];
  for (auto& part : parts) {
    if (!getU32(blob, at, n) || at + n > blob.size()) return Error{ErrorCode::Parse, "VST3: truncated state"};
    part = blob.subspan(at, n);
    at += n;
  }
  const auto stream = [](std::span<const uint8_t> p) {
    return owned(new MemoryStream(const_cast<uint8_t*>(p.data()), TSize(p.size())));
  };
  if (m.component->setState(stream(parts[0])) != kResultOk) return Error{ErrorCode::Device, "VST3: setState failed"};
  if (m.controller && !m.singleComponent) {
    m.controller->setComponentState(stream(parts[0]));
    if (!parts[1].empty()) m.controller->setState(stream(parts[1]));
  }
  return Ok{};
}

uint32_t Vst3Instance::paramCount() {
  return impl_->controller ? uint32_t(std::max(0, impl_->controller->getParameterCount())) : 0;
}

Result<ParamInfo> Vst3Instance::paramInfo(uint32_t index) {
  if (!impl_->controller) return Error{ErrorCode::NotFound, "VST3: no controller"};
  ParameterInfo pi{};
  if (impl_->controller->getParameterInfo(int32(index), pi) != kResultOk)
    return Error{ErrorCode::NotFound, "VST3: no parameter at that index"};
  ParamInfo out;
  out.id = pi.id;
  out.name = toUtf8(pi.title);
  out.defaultValue = pi.defaultNormalizedValue;
  out.steps = pi.stepCount;
  if (pi.flags & ParameterInfo::kCanAutomate) out.flags |= ParamInfo::Automatable;
  if (pi.flags & ParameterInfo::kIsHidden) out.flags |= ParamInfo::Hidden;
  if (pi.flags & ParameterInfo::kIsReadOnly) out.flags |= ParamInfo::ReadOnly;
  if (pi.flags & ParameterInfo::kIsBypass) out.flags |= ParamInfo::Bypass;
  return out;
}

std::vector<uint32_t> Vst3Instance::midiParams() {
  impl_->readMidiMap();
  std::vector<uint32_t> ids(impl_->midiMap.begin(), impl_->midiMap.end());
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  if (!ids.empty() && ids.back() == kNoParam) ids.pop_back();
  return ids;
}

double Vst3Instance::getParam(uint32_t id) {
  return impl_->controller ? impl_->controller->getParamNormalized(id) : 0.0;
}

void Vst3Instance::setParam(uint32_t id, double v) {
  v = std::clamp(v, 0.0, 1.0);
  if (impl_->controller) impl_->controller->setParamNormalized(id, v);
  if (!impl_->pending.tryPush({id, v})) impl_->droppedPending.fetch_add(1, std::memory_order_relaxed);
}

void Vst3Instance::setControllerParam(uint32_t id, double v) {  // VP.13a (review M3): the controller only
  if (impl_->controller) impl_->controller->setParamNormalized(id, std::clamp(v, 0.0, 1.0));
}

uint32_t Vst3Instance::latency() { return impl_->processor->getLatencySamples(); }
uint32_t Vst3Instance::tail() {
  const uint32 t = impl_->processor->getTailSamples();
  return t == kInfiniteTail ? pq::plugins::kInfiniteTail : t;
}

bool Vst3Instance::hasEditor() {
  Impl& m = *impl_;
  if (m.view) return true;
  if (m.hasEditor < 0) {
    IPtr<IPlugView> v = m.controller ? owned(m.controller->createView(ViewType::kEditor)) : nullptr;
    m.hasEditor = v && v->isPlatformTypeSupported(kPlatformTypeHWND) == kResultTrue ? 1 : 0;
    if (m.hasEditor == 1) m.probed = v;  // BR.S: the open that follows uses it
  }
  return m.hasEditor == 1;
}

Status Vst3Instance::openEditor(void* parent) {
  Impl& m = *impl_;
  if (m.view) return Ok{};
  if (!m.controller) return Error{ErrorCode::Unsupported, "VST3: no controller"};
  IPtr<IPlugView> v = m.probed ? m.probed : owned(m.controller->createView(ViewType::kEditor));  // BR.S: one createView
  m.probed = nullptr;
  if (!v) return Error{ErrorCode::Unsupported, "VST3: no editor"};
  m.hasEditor = 1;
  if (v->isPlatformTypeSupported(kPlatformTypeHWND) != kResultTrue)
    return Error{ErrorCode::Unsupported, "VST3: the editor does not support HWND"};
  v->setFrame(m.frame.get());
  if (v->attached(parent, kPlatformTypeHWND) != kResultOk) {
    v->setFrame(nullptr);
    return Error{ErrorCode::Device, "VST3: the editor failed to attach"};
  }
  m.view = v;
  return Ok{};
}

void Vst3Instance::closeEditor() {
  Impl& m = *impl_;
  if (!m.view) return;
  m.view->removed();
  m.view->setFrame(nullptr);
  m.view.reset();
}

bool Vst3Instance::editorOpen() const noexcept { return impl_->view != nullptr; }

std::string Vst3Instance::paramText(uint32_t id, double v) {
  Impl& m = *impl_;
  if (!m.controller) return {};
  String128 text{};
  if (m.controller->getParamStringByValue(id, v, text) != kResultOk) return {};
  std::string out = toUtf8(text);
  if (out.empty()) return out;
  if (const Impl::InfoEntry* e = m.infoOf(id); e != nullptr && !e->units.empty() && out.find(e->units) == std::string::npos) out += " " + e->units;
  return out;
}

std::string Vst3Instance::paramName(uint32_t id) {
  const Impl::InfoEntry* e = impl_->infoOf(id);
  return e != nullptr ? e->title : std::string();
}

void Vst3Instance::forgetParamInfo() noexcept { impl_->infoRead = false; }

void Vst3Instance::abandonEditor() noexcept {
  // (take(): the reference is kept, so no release() runs plugin code; the view leaks with whatever it holds)
  if (impl_->probed) (void)impl_->probed.take();  // (BR.S: the view of the probe too)
  if (!impl_->view) return;
  // (its module stays loaded for the life of the process: its windows' timers or threads may still run its code)
  HMODULE pin = nullptr;
  (void)GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                           reinterpret_cast<LPCWSTR>(*reinterpret_cast<void**>(impl_->view.get())), &pin);
  (void)impl_->view.take();
  impl_->frame->detach();
  (void)impl_->frame.release();  // (the leaked view may still call it)
  impl_->frame = std::make_unique<PlugFrameImpl>(impl_->requests);
}

EditorSize Vst3Instance::editorSize() {
  if (!impl_->view) return {};
  ViewRect r{};
  if (impl_->view->getSize(&r) != kResultOk) return {};
  return {uint32_t(std::max(0, r.getWidth())), uint32_t(std::max(0, r.getHeight()))};
}

bool Vst3Instance::editorCanResize() { return impl_->view && impl_->view->canResize() == kResultTrue; }

EditorSize Vst3Instance::setEditorSize(uint32_t w, uint32_t h) {
  if (!impl_->view) return {};
  ViewRect r{0, 0, int32(w), int32(h)};
  impl_->view->checkSizeConstraint(&r);
  impl_->view->onSize(&r);
  return editorSize();
}

bool Vst3Instance::setEditorScale(double scale) {
  if (!impl_->view) return false;
  FUnknownPtr<IPlugViewContentScaleSupport> cs(impl_->view.get());
  return cs && cs->setContentScaleFactor(static_cast<IPlugViewContentScaleSupport::ScaleFactor>(scale)) == kResultTrue;
}

}  // namespace pq::plugins
