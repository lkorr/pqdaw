// pq_test_fx (VP.3): stereo out = in · 2 · gain + sidechain, as a VST3 (PQ_FX_VST3) or a CLAP (PQ_FX_CLAP) from one
// file. Param 1 "Gain", normalised 0 … 1 (default 0.5 = unity). VP.4 (VST3 only): param 2 "Latency", 4096 steps,
// frames = round(v · 4096): the output is delayed by that many frames and reported as the latency (a change restarts
// the component, kLatencyChanged). `pq_test_fx_process_count()` counts process calls (of every instance in the file).
// VP.4b: param 3 "Tail" (VST3 only): frames = round(v · 48000), its reported tail; the lifecycle log
// (pq_test_fx_lifecycle, tests/plugins/pq_test_plugin_api.h): which thread created, activated (at which rate, offline or
// not), deactivated and destroyed an instance, and which ran its first process call after each activation. VP.13a: its
// state starts with "PQFX" (another plugin's state is refused and logged: kPqFxForeignState); VST3 param 4 "Peak", the
// output's block peak reported by the processor as an output parameter change (a point every 16 frames up to it).

#include <windows.h>  // (WIN32_LEAN_AND_MEAN, NOMINMAX: the build's)

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <vector>

#include "../pq_test_plugin_api.h"

namespace {
std::atomic<uint64_t> gProcessCount{0};
std::atomic<uint32_t> gMono{0};  // AQ.13: PqTestFxMono, of the instances made from now on
constexpr uint32_t kFxStateMagic = 0x58465150;  // "PQFX" (VP.13a)

// The lifecycle log (a test plugin: a lock is fine, also in process — once per activation).
std::mutex gLifeMu;
std::vector<PqTestFxLife> gLife;
void life(uint32_t kind, double rate = 0, bool offline = false, uint32_t maxBlock = 0) {
  std::lock_guard lock(gLifeMu);
  if (gLife.size() < 1024) gLife.push_back(PqTestFxLife{kind, uint32_t(GetCurrentThreadId()), rate, offline ? 1u : 0u, maxBlock});
}

struct FxCore {
  static constexpr uint32_t kRing = 32768;  // > the largest latency (4096) + the echo (24000) + a block
  std::atomic<double> gain{0.5};
  std::atomic<double> latency{0.0};
  std::atomic<double> tail{0.0};
  std::atomic<double> echo{0.0};   // BR22.M: VST3 param 5 "Echo": v > 0: a second copy of the output v · 24000 frames later
  std::atomic<bool> fresh{false};  // activated, no process call since (the lifecycle log's first-process entry)
  float peak = 0.0f;               // VP.13a: the last block's output peak (VST3 param 4)
  std::vector<float> ring[2] = {std::vector<float>(kRing, 0.0f), std::vector<float>(kRing, 0.0f)};
  uint32_t pos = 0;
  uint32_t latencyFrames() const { return uint32_t(std::lround(std::clamp(latency.load(), 0.0, 1.0) * 4096.0)); }
  uint32_t tailFrames() const { return uint32_t(std::lround(std::clamp(tail.load(), 0.0, 1.0) * 48000.0)); }
  void run(const float* const* in, uint32_t nin, const float* const* sc, uint32_t nsc, float* const* out, uint32_t nout,
           uint32_t frames) {
    gProcessCount.fetch_add(1, std::memory_order_relaxed);
    if (fresh.exchange(false)) life(kPqFxFirstProcess);
    const float g = float(2.0 * gain.load());
    const uint32_t lat = latencyFrames();
    const uint32_t ech = uint32_t(std::lround(std::clamp(echo.load(), 0.0, 1.0) * 24000.0));
    peak = 0.0f;
    for (uint32_t i = 0; i < frames; ++i) {
      const uint32_t w = (pos + i) & (kRing - 1), r = (pos + i + kRing - lat) & (kRing - 1);
      for (uint32_t c = 0; c < 2; ++c) {
        const float x = c < nin && in ? in[c][i] : 0.0f;
        const float s = c < nsc && sc ? sc[c][i] : 0.0f;
        ring[c][w] = x * g + s;
        const float y = ring[c][r] + (ech != 0 ? ring[c][(r + kRing - ech) & (kRing - 1)] : 0.0f);
        if (c < nout) out[c][i] = y;
        peak = std::max(peak, std::fabs(y));
      }
    }
    pos = (pos + frames) & (kRing - 1);
  }
};
}  // namespace

extern "C" __declspec(dllexport) uint64_t pq_test_fx_process_count() { return gProcessCount.load(); }
extern "C" __declspec(dllexport) void pq_test_fx_set_mono(uint32_t mode) { gMono.store(mode); }
extern "C" __declspec(dllexport) uint32_t pq_test_fx_lifecycle(PqTestFxLife* out, uint32_t max) {
  std::lock_guard lock(gLifeMu);
  const uint32_t n = std::min<uint32_t>(max, uint32_t(gLife.size()));
  std::copy(gLife.begin(), gLife.begin() + n, out);
  gLife.erase(gLife.begin(), gLife.begin() + n);
  return n;
}

#ifdef PQ_FX_VST3
#include "base/source/fstreamer.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {
class FxVst3 : public SingleComponentEffect {
public:
  FxVst3() { life(kPqFxCreate); }
  ~FxVst3() override { life(kPqFxDestroy); }
  static FUnknown* createInstance(void*) { return static_cast<IAudioProcessor*>(new FxVst3()); }
  tresult PLUGIN_API initialize(FUnknown* ctx) override {
    if (SingleComponentEffect::initialize(ctx) != kResultOk) return kResultFalse;
    addAudioInput(STR16("In"), mono_ != 0 ? SpeakerArr::kMono : SpeakerArr::kStereo);
    addAudioInput(STR16("Sidechain"), SpeakerArr::kStereo, kAux);
    addAudioOutput(STR16("Out"), mono_ != 0 ? SpeakerArr::kMono : SpeakerArr::kStereo);
    parameters.addParameter(STR16("Gain"), nullptr, 0, 0.5, ParameterInfo::kCanAutomate, 1);
    parameters.addParameter(STR16("Latency"), STR16("frames"), 4096, 0.0, ParameterInfo::kCanAutomate, 2);
    parameters.addParameter(STR16("Tail"), STR16("frames"), 0, 0.0, ParameterInfo::kCanAutomate, 3);
    parameters.addParameter(STR16("Peak"), nullptr, 0, 0.0, ParameterInfo::kIsReadOnly, 4);  // VP.13a: an output
    parameters.addParameter(STR16("Echo"), nullptr, 0, 0.0, ParameterInfo::kCanAutomate, 5);  // BR22.M: no tail reported
    return kResultOk;
  }
  uint32 PLUGIN_API getLatencySamples() override { return core_.latencyFrames(); }
  uint32 PLUGIN_API getTailSamples() override { return core_.tailFrames(); }
  // Controller side (main thread): a latency change is reported at once and restarts the component.
  tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue v) override {
    const bool latencyChanged = id == 2 && getParamNormalized(id) != v;
    tresult r = SingleComponentEffect::setParamNormalized(id, v);
    if (latencyChanged) {
      core_.latency.store(v);
      if (componentHandler) componentHandler->restartComponent(kLatencyChanged);
    }
    if (id == 3) core_.tail.store(v);
    return r;
  }
  tresult PLUGIN_API setBusArrangements(SpeakerArrangement* in, int32 numIn, SpeakerArrangement* out, int32 numOut) override {
    if (mono_ == kPqFxMonoOnly) return kResultFalse;
    return SingleComponentEffect::setBusArrangements(in, numIn, out, numOut);
  }
  tresult PLUGIN_API setupProcessing(ProcessSetup& setup) override {
    setup_ = setup;
    return SingleComponentEffect::setupProcessing(setup);
  }
  tresult PLUGIN_API setActive(TBool on) override {
    if (on) {
      life(kPqFxActivate, setup_.sampleRate, setup_.processMode == kOffline, uint32_t(setup_.maxSamplesPerBlock));
      core_.fresh.store(true);
    } else {
      life(kPqFxDeactivate);
    }
    return kResultOk;
  }
  tresult PLUGIN_API setProcessing(TBool) override { return kResultOk; }
  tresult PLUGIN_API process(ProcessData& d) override {
    if (IParameterChanges* pc = d.inputParameterChanges)
      for (int32 i = 0; i < pc->getParameterCount(); ++i) {
        IParamValueQueue* q = pc->getParameterData(i);
        int32 off = 0;
        ParamValue v = 0;
        if (q && q->getPointCount() > 0 && q->getPoint(q->getPointCount() - 1, off, v) == kResultOk) {
          if (q->getParameterId() == 1) core_.gain.store(v);
          if (q->getParameterId() == 2) core_.latency.store(v);
          if (q->getParameterId() == 3) core_.tail.store(v);
          if (q->getParameterId() == 5) core_.echo.store(v);
        }
      }
    if (d.numOutputs < 1) return kResultOk;
    const AudioBusBuffers* in = d.numInputs > 0 ? &d.inputs[0] : nullptr;
    const AudioBusBuffers* sc = d.numInputs > 1 ? &d.inputs[1] : nullptr;
    core_.run(in ? in->channelBuffers32 : nullptr, in ? uint32_t(in->numChannels) : 0,
              sc ? sc->channelBuffers32 : nullptr, sc ? uint32_t(sc->numChannels) : 0, d.outputs[0].channelBuffers32,
              uint32_t(d.outputs[0].numChannels), uint32_t(d.numSamples));
    // VP.13a: the peak as an output parameter change (when it moved): the controller learns it only from the host.
    const ParamValue pk = std::min(1.0, double(core_.peak));
    if (IParameterChanges* oc = d.outputParameterChanges; oc != nullptr && pk != reportedPeak_) {
      int32 qi = 0, pi = 0;
      if (IParamValueQueue* q = oc->addParameterData(4, qi)) {  // OPT I6: a ramp of many points, the peak its last
        for (int32 off = 0; off < d.numSamples - 1; off += 16) q->addPoint(off, pk * off / d.numSamples, pi);
        q->addPoint(std::max<int32>(d.numSamples - 1, 0), pk, pi);
      }
      reportedPeak_ = pk;
    }
    return kResultOk;
  }
  tresult PLUGIN_API getState(IBStream* s) override {
    IBStreamer w(s, kLittleEndian);
    w.writeInt32u(kFxStateMagic);
    w.writeDouble(core_.gain.load());
    w.writeDouble(core_.latency.load());
    return kResultOk;
  }
  tresult PLUGIN_API setState(IBStream* s) override {
    IBStreamer r(s, kLittleEndian);
    uint32 magic = 0;
    if (!r.readInt32u(magic) || magic != kFxStateMagic) {  // VP.13a: another plugin's state
      life(kPqFxForeignState);
      return kResultFalse;
    }
    life(kPqFxLoadState);
    double g = 0;
    if (!r.readDouble(g)) return kResultFalse;
    core_.gain.store(g);
    SingleComponentEffect::setParamNormalized(1, g);
    double lat = 0;
    if (r.readDouble(lat)) {
      core_.latency.store(lat);
      SingleComponentEffect::setParamNormalized(2, lat);
    }
    return kResultOk;
  }

private:
  FxCore core_;
  const uint32_t mono_ = gMono.load();
  ProcessSetup setup_{};
  ParamValue reportedPeak_ = -1.0;
};
}  // namespace

bool InitModule() { return true; }
bool DeinitModule() { return true; }

BEGIN_FACTORY_DEF("pqdaw tests", "https://example.invalid/pqdaw", "mailto:tests@example.invalid")
DEF_CLASS2(INLINE_UID(0x7051D41A, 0x5E3C4B10, 0x9A7F2C11, 0x00000002), PClassInfo::kManyInstances,
           kVstAudioEffectClass, "pq_test_fx", Vst::kDistributable, "Fx", "1.0.0", kVstVersionString,
           FxVst3::createInstance)
END_FACTORY
#endif

#ifdef PQ_FX_CLAP
#include <clap/clap.h>

namespace {
struct Fx {
  clap_plugin_t plugin{};
  FxCore core;
  bool offline = false;  // CLAP render extension
  uint32_t mono = gMono.load();
};
Fx* self(const clap_plugin_t* p) { return static_cast<Fx*>(p->plugin_data); }

const char* const kFeatures[] = {CLAP_PLUGIN_FEATURE_AUDIO_EFFECT, nullptr};
const clap_plugin_descriptor_t kDesc = {CLAP_VERSION_INIT, "dev.pqdaw.tests.fx", "pq_test_fx", "pqdaw tests", "", "",
                                        "", "1.0.0", "pqdaw test fx", kFeatures};

const clap_plugin_audio_ports_t kPorts{
    [](const clap_plugin_t*, bool isInput) -> uint32_t { return isInput ? 2 : 1; },
    [](const clap_plugin_t* p, uint32_t index, bool isInput, clap_audio_port_info_t* info) -> bool {
      if (index > (isInput ? 1u : 0u)) return false;
      info->id = index;
      std::snprintf(info->name, sizeof info->name, "%s", isInput ? (index == 0 ? "In" : "Sidechain") : "Out");
      info->flags = index == 0 ? CLAP_AUDIO_PORT_IS_MAIN : 0;
      const bool one = index == 0 && self(p)->mono != 0;
      info->channel_count = one ? 1 : 2;
      info->port_type = one ? CLAP_PORT_MONO : CLAP_PORT_STEREO;
      info->in_place_pair = CLAP_INVALID_ID;
      return true;
    }};

void applyParams(Fx& f, const clap_input_events_t* in) {
  const uint32_t n = in ? in->size(in) : 0;
  for (uint32_t i = 0; i < n; ++i) {
    const clap_event_header_t* h = in->get(in, i);
    if (h->space_id == CLAP_CORE_EVENT_SPACE_ID && h->type == CLAP_EVENT_PARAM_VALUE) {
      const auto* p = reinterpret_cast<const clap_event_param_value_t*>(h);
      if (p->param_id == 1) f.core.gain.store(p->value);
    }
  }
}

const clap_plugin_params_t kParams{
    [](const clap_plugin_t*) -> uint32_t { return 1; },
    [](const clap_plugin_t*, uint32_t index, clap_param_info_t* info) -> bool {
      if (index != 0) return false;
      *info = clap_param_info_t{};
      info->id = 1;
      info->flags = CLAP_PARAM_IS_AUTOMATABLE;
      info->min_value = 0;
      info->max_value = 1;
      info->default_value = 0.5;
      std::snprintf(info->name, sizeof info->name, "Gain");
      return true;
    },
    [](const clap_plugin_t* p, clap_id id, double* out) -> bool {
      if (id != 1) return false;
      *out = self(p)->core.gain.load();
      return true;
    },
    [](const clap_plugin_t*, clap_id, double v, char* out, uint32_t n) -> bool {
      std::snprintf(out, n, "%.3f", v);
      return true;
    },
    [](const clap_plugin_t*, clap_id, const char*, double*) -> bool { return false; },
    [](const clap_plugin_t* p, const clap_input_events_t* in, const clap_output_events_t*) { applyParams(*self(p), in); }};

const clap_plugin_state_t kState{
    [](const clap_plugin_t* p, const clap_ostream_t* os) -> bool {
      const double g = self(p)->core.gain.load();
      return os->write(os, &kFxStateMagic, sizeof kFxStateMagic) == int64_t(sizeof kFxStateMagic) &&
             os->write(os, &g, sizeof g) == int64_t(sizeof g);
    },
    [](const clap_plugin_t* p, const clap_istream_t* is) -> bool {
      uint32_t magic = 0;
      if (is->read(is, &magic, sizeof magic) != int64_t(sizeof magic) || magic != kFxStateMagic) {  // VP.13a
        life(kPqFxForeignState);
        return false;
      }
      life(kPqFxLoadState);
      double g = 0;
      if (is->read(is, &g, sizeof g) != int64_t(sizeof g)) return false;
      self(p)->core.gain.store(g);
      return true;
    }};

const clap_plugin_render_t kRender{
    [](const clap_plugin_t*) -> bool { return false; },
    [](const clap_plugin_t* p, clap_plugin_render_mode mode) -> bool {
      self(p)->offline = mode == CLAP_RENDER_OFFLINE;
      return true;
    }};

const clap_plugin_t* create(const clap_host_t*) {
  auto* f = new Fx();
  life(kPqFxCreate);
  f->plugin.desc = &kDesc;
  f->plugin.plugin_data = f;
  f->plugin.init = [](const clap_plugin_t*) -> bool { return true; };
  f->plugin.destroy = [](const clap_plugin_t* p) {
    life(kPqFxDestroy);
    delete self(p);
  };
  f->plugin.activate = [](const clap_plugin_t* p, double rate, uint32_t, uint32_t maxFrames) -> bool {
    life(kPqFxActivate, rate, self(p)->offline, maxFrames);
    self(p)->core.fresh.store(true);
    return true;
  };
  f->plugin.deactivate = [](const clap_plugin_t*) { life(kPqFxDeactivate); };
  f->plugin.start_processing = [](const clap_plugin_t*) -> bool { return true; };
  f->plugin.stop_processing = [](const clap_plugin_t*) {};
  f->plugin.reset = [](const clap_plugin_t*) {};
  f->plugin.process = [](const clap_plugin_t* p, const clap_process_t* pr) -> clap_process_status {
    Fx& x = *self(p);
    applyParams(x, pr->in_events);
    if (pr->audio_outputs_count < 1) return CLAP_PROCESS_CONTINUE;
    const clap_audio_buffer_t* in = pr->audio_inputs_count > 0 ? &pr->audio_inputs[0] : nullptr;
    const clap_audio_buffer_t* sc = pr->audio_inputs_count > 1 ? &pr->audio_inputs[1] : nullptr;
    x.core.run(in ? in->data32 : nullptr, in ? in->channel_count : 0, sc ? sc->data32 : nullptr,
               sc ? sc->channel_count : 0, pr->audio_outputs[0].data32, pr->audio_outputs[0].channel_count,
               pr->frames_count);
    return CLAP_PROCESS_CONTINUE;
  };
  f->plugin.get_extension = [](const clap_plugin_t*, const char* id) -> const void* {
    if (!std::strcmp(id, CLAP_EXT_AUDIO_PORTS)) return &kPorts;
    if (!std::strcmp(id, CLAP_EXT_PARAMS)) return &kParams;
    if (!std::strcmp(id, CLAP_EXT_STATE)) return &kState;
    if (!std::strcmp(id, CLAP_EXT_RENDER)) return &kRender;
    return nullptr;
  };
  f->plugin.on_main_thread = [](const clap_plugin_t*) {};
  return &f->plugin;
}

const clap_plugin_factory_t kFactory{
    [](const clap_plugin_factory_t*) -> uint32_t { return 1; },
    [](const clap_plugin_factory_t*, uint32_t i) -> const clap_plugin_descriptor_t* { return i == 0 ? &kDesc : nullptr; },
    [](const clap_plugin_factory_t*, const clap_host_t* h, const char* id) -> const clap_plugin_t* {
      return std::strcmp(id, kDesc.id) == 0 ? create(h) : nullptr;
    }};
}  // namespace

extern "C" __declspec(dllexport) const clap_plugin_entry_t clap_entry = {
    CLAP_VERSION_INIT, [](const char*) -> bool { return true; }, [] {},
    [](const char* id) -> const void* { return std::strcmp(id, CLAP_PLUGIN_FACTORY_ID) == 0 ? &kFactory : nullptr; }};
#endif
