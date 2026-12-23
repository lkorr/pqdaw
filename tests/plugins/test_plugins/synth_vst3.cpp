// pq_test_synth as a VST3 (SingleComponentEffect): events and parameter points → SynthCore; note-expression tuning
// (INoteExpressionController), pitch bend through IMidiMapping (params 100 + channel), an IPlugView editor.

#include <algorithm>
#include <vector>

#include "synth_core.h"

#include "base/source/fstreamer.h"
#include "pluginterfaces/base/ibstream.h"
#include "pluginterfaces/base/ustring.h"
#include <cstring>
#include "pluginterfaces/vst/ivstevents.h"
#include "pluginterfaces/vst/ivstmidicontrollers.h"
#include "pluginterfaces/vst/ivstnoteexpression.h"
#include "pluginterfaces/vst/ivstparameterchanges.h"
#include "public.sdk/source/common/pluginview.h"
#include "public.sdk/source/main/pluginfactory.h"
#include "public.sdk/source/vst/vstsinglecomponenteffect.h"

using namespace Steinberg;
using namespace Steinberg::Vst;

namespace {

class SynthView : public CPluginView {
public:
  SynthView() {
    ViewRect r(0, 0, pqtest::kEditorW, pqtest::kEditorH);
    setRect(r);
  }
  tresult PLUGIN_API isPlatformTypeSupported(FIDString type) override {
    return std::strcmp(type, kPlatformTypeHWND) == 0 ? kResultTrue : kResultFalse;
  }
  void attachedToParent() override { hwnd_ = pqtest::createEditor(systemWindow, rect.getWidth(), rect.getHeight()); }
  void removedFromParent() override {
    pqtest::destroyEditor(hwnd_);
    hwnd_ = nullptr;
  }
  tresult PLUGIN_API canResize() override { return (pqtest::mode() & kPqModeFixedSize) == 0 ? kResultTrue : kResultFalse; }  // PB.5
  tresult PLUGIN_API checkSizeConstraint(ViewRect* r) override {
    if (r->getWidth() < pqtest::kEditorMinW) r->right = r->left + pqtest::kEditorMinW;
    if (r->getHeight() < pqtest::kEditorMinH) r->bottom = r->top + pqtest::kEditorMinH;
    return kResultTrue;
  }
  tresult PLUGIN_API onSize(ViewRect* r) override {
    pqtest::misbehaveOnSize();  // PB.6
    checkSizeConstraint(r);
    CPluginView::onSize(r);
    pqtest::resizeEditor(hwnd_, r->getWidth(), r->getHeight());
    if ((pqtest::mode() & kPqModeResizeEcho) != 0 && plugFrame) {  // PB.6: asks for one px more, from inside onSize
      ViewRect more(0, 0, r->getWidth() + 1, r->getHeight());
      plugFrame->resizeView(this, &more);
    }
    return kResultTrue;
  }

private:
  void* hwnd_ = nullptr;
};

class SynthVst3 : public SingleComponentEffect, public INoteExpressionController, public IMidiMapping {
public:
  static FUnknown* createInstance(void*) { return static_cast<IAudioProcessor*>(new SynthVst3()); }

  tresult PLUGIN_API initialize(FUnknown* context) override {
    if (!pqtest::onOleSta()) return kResultFalse;  // VP.6b
    if (SingleComponentEffect::initialize(context) != kResultOk) return kResultFalse;
    addEventInput(STR16("Notes"), 16);
    addAudioOutput(STR16("Out"), SpeakerArr::kStereo);
    parameters.addParameter(STR16("Gain"), nullptr, 0, 0.5, ParameterInfo::kCanAutomate, pqtest::kGain);
    parameters.addParameter(STR16("Latency"), STR16("frames"), pqtest::kLatencySteps, 0.0, ParameterInfo::kCanAutomate,
                            pqtest::kLatency);
    parameters.addParameter(STR16("State"), nullptr, pqtest::kStateSteps, 0.0, ParameterInfo::kIsReadOnly, pqtest::kState);
    for (int ch = 0; ch < 16; ++ch)
      parameters.addParameter(STR16("Bend"), nullptr, 0, 0.5, ParameterInfo::kIsHidden, ParamID(pqtest::kBendBase + ch));
    return kResultOk;
  }

  tresult PLUGIN_API setupProcessing(ProcessSetup& s) override {
    sampleRate_ = s.sampleRate;
    maxBlock_ = uint32(s.maxSamplesPerBlock);
    return SingleComponentEffect::setupProcessing(s);
  }
  tresult PLUGIN_API setActive(TBool state) override {
    if (state) {
      core_.activate(sampleRate_, maxBlock_);
      PqTestLogEntry l;
      l.kind = kPqLogActivate;
      pqtest::logEvent(l);
      // VP.13a: announces its (unchanged) latency in every activation (the host must not restart for it).
      if ((pqtest::mode() & kPqModeLatencyEveryActivate) != 0 && componentHandler)
        componentHandler->restartComponent(kLatencyChanged);
    }
    return kResultOk;
  }
  tresult PLUGIN_API setProcessing(TBool) override { return kResultOk; }
  uint32 PLUGIN_API getLatencySamples() override { return core_.latencyFrames(); }

  tresult PLUGIN_API process(ProcessData& data) override {
    events_.clear();
    if (IParameterChanges* pc = data.inputParameterChanges) {
      for (int32 i = 0; i < pc->getParameterCount(); ++i) {
        IParamValueQueue* q = pc->getParameterData(i);
        if (!q) continue;
        const ParamID id = q->getParameterId();
        for (int32 p = 0; p < q->getPointCount(); ++p) {
          int32 off = 0;
          ParamValue v = 0;
          if (q->getPoint(p, off, v) != kResultOk) continue;
          pqtest::SynthEvent e;
          e.offset = uint32_t(std::max(0, off));
          if (id >= pqtest::kBendBase && id < pqtest::kBendBase + 16) {
            e.kind = pqtest::SynthEvent::Bend;
            e.channel = int32_t(id - pqtest::kBendBase);
            e.value = v * 2.0 - 1.0;
          } else {
            e.kind = pqtest::SynthEvent::Param;
            e.paramId = id;
            e.value = v;
          }
          events_.push_back(e);
        }
      }
    }
    if (IEventList* el = data.inputEvents) {
      for (int32 i = 0; i < el->getEventCount(); ++i) {
        Event ev{};
        if (el->getEvent(i, ev) != kResultOk) continue;
        pqtest::SynthEvent e;
        e.offset = uint32_t(std::max(0, ev.sampleOffset));
        switch (ev.type) {
          case Event::kNoteOnEvent:
            e.kind = pqtest::SynthEvent::NoteOn;
            e.key = ev.noteOn.pitch;
            e.channel = ev.noteOn.channel;
            e.noteId = ev.noteOn.noteId;
            e.value = ev.noteOn.velocity;
            // Exercise the host from inside process: a message allocated by the host (pqdaw's heap).
            if (IMessage* m = allocateMessage()) m->release();
            break;
          case Event::kNoteOffEvent:
            e.kind = pqtest::SynthEvent::NoteOff;
            e.key = ev.noteOff.pitch;
            e.channel = ev.noteOff.channel;
            e.noteId = ev.noteOff.noteId;
            e.value = ev.noteOff.velocity;
            break;
          case Event::kNoteExpressionValueEvent:
            e.noteId = ev.noteExpressionValue.noteId;
            if (ev.noteExpressionValue.typeId == kTuningTypeID) {
              e.kind = pqtest::SynthEvent::Tuning;
              e.value = (ev.noteExpressionValue.value - 0.5) * 240.0;
            } else {
              e.kind = pqtest::SynthEvent::Expression;
              e.expr = int32_t(ev.noteExpressionValue.typeId);
              e.value = ev.noteExpressionValue.value;
            }
            break;
          case Event::kPolyPressureEvent:
            e.kind = pqtest::SynthEvent::Pressure;
            e.key = ev.polyPressure.pitch;
            e.channel = ev.polyPressure.channel;
            e.noteId = ev.polyPressure.noteId;
            e.value = ev.polyPressure.pressure;
            break;
          default: continue;
        }
        events_.push_back(e);
      }
    }
    if (const ProcessContext* c = data.processContext) {  // SW.1: what the host says the transport is
      PqTestTransport t;
      t.flags = kPqTrSamplePos | ((c->state & ProcessContext::kPlaying) ? kPqTrPlaying : 0u) |
                ((c->state & ProcessContext::kCycleActive) ? kPqTrLoop : 0u) |
                ((c->state & ProcessContext::kBarPositionValid) ? kPqTrBar : 0u);
      t.samplePos = c->projectTimeSamples;
      t.steadyPos = (c->state & ProcessContext::kContTimeValid) ? c->continousTimeSamples : -1;
      t.ppq = c->projectTimeMusic;
      t.barStartPpq = c->barPositionMusic;
      t.loopStartPpq = c->cycleStartMusic;
      t.loopEndPpq = c->cycleEndMusic;
      t.sigNumerator = c->timeSigNumerator;
      t.sigDenominator = c->timeSigDenominator;
      pqtest::logTransport(t);
    }
    std::stable_sort(events_.begin(), events_.end(),
                     [](const pqtest::SynthEvent& a, const pqtest::SynthEvent& b) { return a.offset < b.offset; });
    float* const* out = data.numOutputs > 0 ? data.outputs[0].channelBuffers32 : nullptr;
    const uint32_t nch = data.numOutputs > 0 ? uint32_t(data.outputs[0].numChannels) : 0;
    if (out) {
      core_.process(events_.data(), uint32_t(events_.size()), out, nch, uint32_t(data.numSamples));
      data.outputs[0].silenceFlags = 0;
    }
    return kResultOk;
  }

  // Controller side (main thread): the processor learns values through process().
  tresult PLUGIN_API setParamNormalized(ParamID id, ParamValue v) override {
    const bool latencyChanged = id == pqtest::kLatency && getParamNormalized(id) != v;
    tresult r = SingleComponentEffect::setParamNormalized(id, v);
    if (latencyChanged && componentHandler) {
      core_.setParam(id, v);  // reported at once (the host restarts the component to apply it)
      componentHandler->restartComponent(kLatencyChanged);
    }
    return r;
  }
  ParamValue PLUGIN_API getParamNormalized(ParamID id) override {
    if (id == pqtest::kState) return core_.param(id);
    return SingleComponentEffect::getParamNormalized(id);
  }

  tresult PLUGIN_API getState(IBStream* s) override {
    IBStreamer w(s, kLittleEndian);
    w.writeDouble(core_.param(pqtest::kGain));
    w.writeDouble(core_.param(pqtest::kLatency));
    w.writeInt64u(core_.counter());
    return kResultOk;
  }
  tresult PLUGIN_API setState(IBStream* s) override {
    IBStreamer r(s, kLittleEndian);
    double gain = 0, lat = 0;
    uint64 counter = 0;
    if (!r.readDouble(gain) || !r.readDouble(lat) || !r.readInt64u(counter)) return kResultFalse;
    core_.setParam(pqtest::kGain, gain);
    core_.setParam(pqtest::kLatency, lat);
    core_.setCounter(counter);
    SingleComponentEffect::setParamNormalized(pqtest::kGain, gain);
    SingleComponentEffect::setParamNormalized(pqtest::kLatency, lat);
    return kResultOk;
  }

  IPlugView* PLUGIN_API createView(FIDString name) override {
    if (std::strcmp(name, ViewType::kEditor) != 0) return nullptr;
    pqtest::useEditorStack();  // VP.6b
    return new SynthView();
  }

  // INoteExpressionController: tuning on every channel.
  int32 PLUGIN_API getNoteExpressionCount(int32 bus, int16) override { return bus == 0 ? 1 : 0; }
  tresult PLUGIN_API getNoteExpressionInfo(int32 bus, int16, int32 index, NoteExpressionTypeInfo& info) override {
    if (bus != 0 || index != 0) return kResultFalse;
    info = NoteExpressionTypeInfo{};
    info.typeId = kTuningTypeID;
    Steinberg::UString(info.title, 128).assign(STR16("Tuning"));
    Steinberg::UString(info.shortTitle, 128).assign(STR16("Tun"));
    info.unitId = -1;
    info.valueDesc.minimum = 0;
    info.valueDesc.maximum = 1;
    info.valueDesc.defaultValue = 0.5;
    info.flags = NoteExpressionTypeInfo::kIsBipolar;
    return kResultTrue;
  }
  tresult PLUGIN_API getNoteExpressionStringByValue(int32, int16, NoteExpressionTypeID, NoteExpressionValue,
                                                    String128) override {
    return kResultFalse;
  }
  tresult PLUGIN_API getNoteExpressionValueByString(int32, int16, NoteExpressionTypeID, const TChar*,
                                                    NoteExpressionValue&) override {
    return kResultFalse;
  }

  // IMidiMapping: pitch bend of channel ch → param 100 + ch.
  tresult PLUGIN_API getMidiControllerAssignment(int32 bus, int16 channel, CtrlNumber ctrl, ParamID& id) override {
    if (bus != 0 || ctrl != kPitchBend || channel < 0 || channel > 15) return kResultFalse;
    id = ParamID(pqtest::kBendBase + channel);
    return kResultTrue;
  }

  tresult PLUGIN_API queryInterface(const TUID iid, void** obj) override {
    QUERY_INTERFACE(iid, obj, INoteExpressionController::iid, INoteExpressionController)
    QUERY_INTERFACE(iid, obj, IMidiMapping::iid, IMidiMapping)
    return SingleComponentEffect::queryInterface(iid, obj);
  }
  REFCOUNT_METHODS(SingleComponentEffect)

private:
  pqtest::SynthCore core_;
  std::vector<pqtest::SynthEvent> events_ = std::vector<pqtest::SynthEvent>(2048);
  double sampleRate_ = 48000;
  uint32 maxBlock_ = 512;
};

}  // namespace

bool InitModule() { return true; }
bool DeinitModule() { return true; }

BEGIN_FACTORY_DEF("pqdaw tests", "https://example.invalid/pqdaw", "mailto:tests@example.invalid")
DEF_CLASS2(INLINE_UID(0x7051D41A, 0x5E3C4B10, 0x9A7F2C11, 0x00000001), PClassInfo::kManyInstances,
           kVstAudioEffectClass, "pq_test_synth", Vst::kDistributable, "Instrument|Synth", "1.0.0", kVstVersionString,
           SynthVst3::createInstance)
END_FACTORY
