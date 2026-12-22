// Meta-module edit builders (TMM.3): pq/document/edit_ops.h, "Meta modules".
#include "edit_common.h"
#include "pq/document/meta.h"
#include "pq/meta/registry.h"
#include "pq/meta/convolver.h"
#include "pq/meta/imager.h"
#include "pq/meta/sampler.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_meta.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_reverb.h"
#include "pq/document/midi_key.h"
#include "pq/dsp/warp_voice.h"

#include <algorithm>
#include <cmath>

namespace pq::doc::ops {

using namespace detail;

namespace {

// The device and, for a nested path without state, the AddMetaInstance of its default state (into `e`).
Result<const Device*> prepare(const Project& p, Edit& e, DeviceId device, const std::string& path, std::string_view type) {
  const DeviceLoc l = findDevice(p, device);
  if (!l.track) return notFound("device not found");
  e.devices.push_back(device);
  e.tracks.push_back(l.track->id);
  if (!path.empty() && l.device->metaAt(path) == nullptr) {
    const meta::Type* t = meta::findType(type);
    if (t == nullptr) return invalid("unknown meta module type '" + std::string(type) + "'");
    batchOf(e).commands.push_back(AddMetaInstance{device, path, defaultMetaInstance(*t)});
  }
  return l.device;
}

}  // namespace

EditResult setMetaParam(const Project& p, DeviceId device, std::string path, std::string_view type, std::string param,
                        std::optional<double> value) {
  Edit e = makeEdit("Meta Module Parameter");
  Result<const Device*> d = prepare(p, e, device, path, type);
  if (!d) return std::move(d).error();
  batchOf(e).commands.push_back(SetMetaParam{device, std::move(path), std::move(param), value});
  return e;
}

EditResult setMetaParamValue(const Project& p, DeviceId device, std::string path, std::string_view type, std::string param,
                             double value) {  // GU.1
  const DeviceLoc l = findDevice(p, device);
  if (!l.track) return notFound("device not found");
  const meta::Type* t = meta::findType(path.empty() ? metaDeviceType(*l.device) : type);
  if (t == nullptr) return notFound("unknown meta module type");
  const int32_t i = t->paramIndex(param);
  if (i < 0) return invalid("'" + param + "' is not a param of " + std::string(t->id));
  const auto k = static_cast<size_t>(i);
  const double now = metaParamPosition(*l.device, path, *t, k);
  const double pos = dsp::curvePosition(metaParamCurve(*l.device, path, *t, k), value, now);
  return setMetaParam(p, device, std::move(path), type, std::move(param), pos);
}

EditResult setMetaSetting(const Project& p, DeviceId device, std::string path, std::string_view type, std::string setting,
                          std::optional<double> value) {
  Edit e = makeEdit("Meta Module Setting");
  Result<const Device*> d = prepare(p, e, device, path, type);
  if (!d) return std::move(d).error();
  batchOf(e).commands.push_back(SetMetaSetting{device, std::move(path), std::move(setting), value});
  return e;
}

EditResult setMetaData(const Project& p, DeviceId device, std::string path, std::string_view type, meta::DataPtr data) {
  Edit e = makeEdit("Edit Meta Module Data");
  Result<const Device*> d = prepare(p, e, device, path, type);
  if (!d) return std::move(d).error();
  if (path.empty() && (*d)->metaAt("") == nullptr) {  // a chain device's "" entry (always made with it; restored here)
    const meta::Type* t = meta::findType(metaDeviceType(**d));
    if (t == nullptr) return invalid("not a meta device");
    batchOf(e).commands.push_back(AddMetaInstance{device, "", defaultMetaInstance(*t)});
  }
  batchOf(e).commands.push_back(SetMetaData{device, std::move(path), std::move(data)});
  return e;
}

// SM.3: a Sampler's sample (pq/document/edit_ops.h).
EditResult setSamplerSample(const Project& p, DeviceId sampler, SampleId sample, std::optional<double> rootHz,
                            std::vector<float> slices) {
  const DeviceLoc l = findDevice(p, sampler);
  if (!l.track) return notFound("device not found");
  auto isEngine = [](const Device& d) { return isMetaDevice(d) && metaDeviceType(d) == "sampler"; };
  DeviceId engine;
  if (isEngine(*l.device)) {
    engine = sampler;
  } else if (isGroupDevice(*l.device)) {
    forEachDeviceIn(l.track->devices, [&](const Device& d) {
      if (!engine.valid() && d.group == sampler && isEngine(d)) engine = d.id;
    });
  }
  if (!engine.valid()) return invalid("not a Sampler");
  if (sample.valid() && findSample(p, sample) == nullptr) return notFound("sample not found");
  for (const float f : slices)
    if (!(f >= 0.0f) || !std::isfinite(f)) return invalid("a slice must be a frame ≥ 0");
  std::sort(slices.begin(), slices.end());
  slices.erase(std::unique(slices.begin(), slices.end()), slices.end());
  const double hz = rootHz && *rootHz > 0.0 && std::isfinite(*rootHz) ? *rootHz : meta::kSamplerDefaultRoot;
  Result<Edit> data = setMetaData(p, engine, "", "sampler", meta::samplerData(sample.valid() ? sample.value : 0, std::move(slices)));
  if (!data) return std::move(data).error();
  Result<Edit> root = setMetaParamValue(p, engine, "", "sampler", "root", hz);
  if (!root) return std::move(root).error();
  Edit e = makeEdit("Set Sampler Sample");
  e.devices.push_back(sampler);
  e.tracks.push_back(l.track->id);
  for (Edit* x : {&*data, &*root})
    for (Command& c : batchOf(*x).commands) batchOf(e).commands.push_back(std::move(c));
  return e;
}


// ---- CV.1: a Convolution Reverb's IR and prep params ---------------------------------------------------------------------

namespace {

struct ConvolverAt {
  DeviceId engine, group;  // group invalid: the engine stands alone
  const Track* track = nullptr;
};
Result<ConvolverAt> convolverAt(const Project& p, DeviceId device) {
  const DeviceLoc l = findDevice(p, device);
  if (!l.track) return notFound("device not found");
  auto isEngine = [](const Device& d) { return isMetaDevice(d) && metaDeviceType(d) == "convolver"; };
  ConvolverAt at;
  at.track = l.track;
  if (isEngine(*l.device)) {
    at.engine = device;
    if (l.device->group.valid() && convolutionInfo(p, l.device->group)) at.group = l.device->group;
  } else if (std::optional<ConvolutionInfo> info = convolutionInfo(p, device)) {
    at.engine = info->roles.convolver;
    at.group = device;
  }
  if (!at.engine.valid()) return invalid("not a Convolution Reverb");
  return at;
}

const meta::DataValue* convolverDataOf(const Project& p, DeviceId engine) {
  const Device* d = findDevice(p, engine).device;
  const MetaInstance* in = d != nullptr ? d->metaAt("") : nullptr;
  return in != nullptr ? in->data.get() : nullptr;
}

}  // namespace

EditResult setConvolutionIr(const Project& p, DeviceId group, SampleId sample) {
  Result<ConvolverAt> at = convolverAt(p, group);
  if (!at) return std::move(at).error();
  if (sample.valid() && findSample(p, sample) == nullptr) return notFound("sample not found");
  const meta::DataValue* old = convolverDataOf(p, at->engine);
  Result<Edit> data = setMetaData(p, at->engine, "", "convolver",
                                  meta::convolverData(sample.valid() ? sample.value : 0, meta::convolverPrep(old),
                                                      meta::convolverBuiltin(old)));
  if (!data) return std::move(data).error();
  Edit e = makeEdit("Set Convolution IR");
  e.devices.push_back(at->engine);
  e.tracks.push_back(at->track->id);
  for (Command& c : batchOf(*data).commands) batchOf(e).commands.push_back(std::move(c));
  return e;
}

EditResult setConvolutionPreset(const Project& p, DeviceId group, dsp::ConvBuiltin k) {
  const std::optional<ConvolutionInfo> info = convolutionInfo(p, group);
  if (!info) return findDevice(p, group).device == nullptr ? notFound("device not found") : invalid("not a Convolution Reverb");
  const ConvPresetValues& pv = convPreset(k);
  Result<Edit> data = setMetaData(p, info->roles.convolver, "", "convolver",
                                  meta::convolverData(0, meta::convolverDefaultPrep(), pv.builtin));
  if (!data) return std::move(data).error();
  Edit e = makeEdit("Convolution Preset");
  e.devices.push_back(info->roles.convolver);
  e.tracks.push_back(findDevice(p, group).track->id);
  for (Command& c : batchOf(*data).commands) batchOf(e).commands.push_back(std::move(c));
  const std::pair<DeviceId, std::pair<ConvRole, double>> knobs[] = {
      {info->roles.predelay, {ConvRole::Predelay, pv.predelay}}, {info->roles.lowCut, {ConvRole::LowCut, pv.lowCut}},
      {info->roles.highCut, {ConvRole::HighCut, pv.highCut}},    {info->roles.width, {ConvRole::Width, pv.width}},
      {info->roles.gain, {ConvRole::Gain, pv.gain}}};
  for (const auto& [block, rv] : knobs) {
    if (!block.valid()) continue;
    const dsp::Curve c = convCurve(rv.first);
    batchOf(e).commands.push_back(SetDeviceParam{block, std::string(kValueParam),
                                                 std::clamp(dsp::curvePosition(c, dsp::curveOutput(c, rv.second), 0.0), 0.0, 1.0)});
  }
  return e;
}

EditResult setConvolutionPrep(const Project& p, DeviceId group, const dsp::ConvPrep& prep) {
  Result<ConvolverAt> at = convolverAt(p, group);
  if (!at) return std::move(at).error();
  const meta::DataValue* old = convolverDataOf(p, at->engine);
  Result<Edit> data = setMetaData(p, at->engine, "", "convolver", meta::convolverData(meta::convolverSample(old), prep));
  if (!data) return std::move(data).error();
  Edit e = makeEdit("Set Convolution IR Prep");
  e.devices.push_back(at->engine);
  e.tracks.push_back(at->track->id);
  for (Command& c : batchOf(*data).commands) batchOf(e).commands.push_back(std::move(c));
  return e;
}

// ---- SI.1: a Stereo Imager's curve ----------------------------------------------------------------------------------------

namespace {

struct ImagerAt {
  DeviceId engine;
  const Track* track = nullptr;
};
Result<ImagerAt> imagerAt(const Project& p, DeviceId device) {
  const DeviceLoc l = findDevice(p, device);
  if (!l.track) return notFound("device not found");
  ImagerAt at;
  at.track = l.track;
  if (isMetaDevice(*l.device) && metaDeviceType(*l.device) == meta::kImagerType) at.engine = device;
  else if (std::optional<StereoImagerInfo> info = stereoImagerInfo(p, device)) at.engine = info->roles.eq;
  if (!at.engine.valid()) return invalid("not a Stereo Imager");
  return at;
}

EditResult imagerDataEdit(const Project& p, const ImagerAt& at, meta::DataPtr value, const char* name) {
  Result<Edit> data = setMetaData(p, at.engine, "", meta::kImagerType, std::move(value));
  if (!data) return std::move(data).error();
  Edit e = makeEdit(name);
  e.devices.push_back(at.engine);
  e.tracks.push_back(at.track->id);
  for (Command& c : batchOf(*data).commands) batchOf(e).commands.push_back(std::move(c));
  return e;
}

}  // namespace

// SL.5: lane `lane`'s own record set to `value` (lanes.h "Lane data"), under the imager edit's name.
EditResult imagerLaneEdit(const Project& p, const ImagerAt& at, uint32_t lane, meta::DataPtr value, const char* name) {
  Result<Edit> data = setMetaLaneData(p, at.engine, lane, std::move(value));
  if (!data) return std::move(data).error();
  batchOf(*data).label = name;
  return data;
}

EditResult setImagerCurve(const Project& p, DeviceId group, std::vector<dsp::ImagerNode> nodes, std::optional<uint32_t> lane) {
  Result<ImagerAt> at = imagerAt(p, group);
  if (!at) return std::move(at).error();
  const Device* d = findDevice(p, at->engine).device;
  const MetaInstance* in = d != nullptr ? d->metaAt("") : nullptr;
  if (lane) {  // SL.5: the lane's own record (its first edit starts from All's)
    const meta::DataValue* own = in != nullptr ? in->laneRecord(*lane) : nullptr;
    const meta::DataValue* from = own != nullptr ? own : in != nullptr ? in->data.get() : nullptr;
    return imagerLaneEdit(p, *at, *lane, meta::imagerWithNodes(from, std::move(nodes)), "Set Imager Curve");
  }
  return imagerDataEdit(p, *at, meta::imagerWithNodes(in != nullptr ? in->data.get() : nullptr, std::move(nodes)), "Set Imager Curve");
}

EditResult setImagerPreset(const Project& p, DeviceId group, ImagerPreset preset, std::optional<uint32_t> lane) {
  Result<ImagerAt> at = imagerAt(p, group);
  if (!at) return std::move(at).error();
  if (lane) return imagerLaneEdit(p, *at, *lane, meta::imagerData(imagerPresetCurve(preset)), "Imager Preset");  // SL.5
  return imagerDataEdit(p, *at, meta::imagerData(imagerPresetCurve(preset)), "Imager Preset");
}

// ---- SM.12: slicing, Slice to Notes ----------------------------------------------------------------------------------

namespace {

// The Sampler engine of `sampler` (the group or the engine itself) and its track; invalid: not a Sampler.
struct SamplerAt {
  DeviceId engine;
  const Track* track = nullptr;
  const Device* device = nullptr;
};
SamplerAt samplerAt(const Project& p, DeviceId sampler) {
  SamplerAt out;
  const DeviceLoc l = findDevice(p, sampler);
  if (!l.track) return out;
  auto isEngine = [](const Device& d) { return isMetaDevice(d) && metaDeviceType(d) == "sampler"; };
  if (isEngine(*l.device)) {
    out.engine = sampler;
    out.device = l.device;
  } else if (isGroupDevice(*l.device)) {
    forEachDeviceIn(l.track->devices, [&](const Device& d) {
      if (!out.engine.valid() && d.group == sampler && isEngine(d)) {
        out.engine = d.id;
        out.device = &d;
      }
    });
  }
  out.track = l.track;
  return out;
}

}  // namespace

DeviceId samplerEngineOf(const Project& p, DeviceId sampler) { return samplerAt(p, sampler).engine; }

double sliceThreshold(double sensitivity) noexcept {
  return kSliceBaseThreshold * std::exp2(3.0 * (1.0 - std::clamp(sensitivity, 0.0, 1.0)));
}

std::vector<float> sliceStarts(const SliceSpec& spec, int64_t frames, double rate, std::span<const double> onsets,
                               std::span<const float> strengths, std::span<const float> markers, double sampleBpm) {
  std::vector<float> out;
  if (frames <= 0 || !(rate > 0.0)) return out;
  out.push_back(0.0f);  // slice 1 always starts the sample
  const auto add = [&](double f) {
    if (f >= 1.0 && f < static_cast<double>(frames)) out.push_back(static_cast<float>(std::round(f)));
  };
  switch (spec.by) {
    case SliceBy::Manual: return {};
    case SliceBy::Transient: {
      const double tau = sliceThreshold(spec.sensitivity);
      for (size_t i = 0; i < onsets.size(); ++i)
        if (i >= strengths.size() || static_cast<double>(strengths[i]) >= tau) add(onsets[i]);
      break;
    }
    case SliceBy::Beat: {  // every `beats` content beats, through the markers (none: sampleBpm)
      const dsp::WarpBeatLaw law(markers, 60.0 * rate / std::max(1.0, sampleBpm));
      const double step = std::max(spec.beats, 1.0 / 64.0);
      const double b0 = law.law.contentAt(0.0), b1 = law.law.contentAt(static_cast<double>(frames));
      for (double q = std::floor(b0 / step + 1.0) * step; q < b1 && out.size() < kMaxSlices; q += step)
        add(law.law.frameAt(q));
      break;
    }
    case SliceBy::Region: {
      const uint32_t n = std::clamp<uint32_t>(spec.count, 1, kMaxSlices);
      for (uint32_t i = 1; i < n; ++i) add(static_cast<double>(frames) * i / n);
      break;
    }
  }
  std::sort(out.begin(), out.end());
  out.erase(std::unique(out.begin(), out.end()), out.end());
  if (out.size() > kMaxSlices) out.resize(kMaxSlices);
  return out;
}

EditResult sliceSampler(const Project& p, DeviceId sampler, const SliceSpec& spec, std::span<const double> onsets,
                        std::span<const float> strengths) {
  const SamplerAt s = samplerAt(p, sampler);
  if (!s.engine.valid()) return invalid("not a Sampler");
  const MetaInstance* inst = s.device->metaAt("");
  const meta::DataPtr data = inst != nullptr ? inst->data : nullptr;
  const uint32_t sid = meta::samplerSample(data.get());
  const SampleRef* ref = sid != 0 ? findSample(p, SampleId{sid}) : nullptr;
  meta::DataPtr d = meta::samplerWith(data.get(), "sliceBy", meta::DataValue::num(static_cast<double>(spec.by)));
  // (only the way's own amount is stored: the others keep what they were)
  if (spec.by == SliceBy::Transient)
    d = meta::samplerWith(d.get(), "sensitivity", meta::DataValue::num(std::clamp(spec.sensitivity, 0.0, 1.0)));
  if (spec.by == SliceBy::Beat) d = meta::samplerWith(d.get(), "sliceBeats", meta::DataValue::num(spec.beats));
  if (spec.by == SliceBy::Region) d = meta::samplerWith(d.get(), "sliceCount", meta::DataValue::num(static_cast<double>(spec.count)));
  if (spec.by != SliceBy::Manual) {
    if (ref == nullptr) return invalid("the Sampler has no sample to slice");
    const meta::Type& t = meta::samplerType();
    const double bpm = metaParamValue(*s.device, "", t, meta::kSmpSampleBpm);
    d = meta::samplerWith(d.get(), "slices",
                          meta::DataValue::floatArray(sliceStarts(spec, ref->frames, ref->rate, onsets, strengths,
                                                                  meta::samplerMarkers(data.get()), bpm)));
  }
  Result<Edit> data2 = setMetaData(p, s.engine, "", "sampler", std::move(d));
  if (!data2) return std::move(data2).error();
  Edit e = makeEdit("Slice Sample");
  e.devices.push_back(sampler);
  e.tracks.push_back(s.track->id);
  for (Command& c : batchOf(*data2).commands) batchOf(e).commands.push_back(std::move(c));
  return e;
}

EditResult sliceToNotes(const Project& p, IdSource& ids, DeviceId sampler, Ticks at) {
  const SamplerAt s = samplerAt(p, sampler);
  if (!s.engine.valid()) return invalid("not a Sampler");
  if (s.track->kind != TrackKind::Midi) return invalid("Slice to Notes needs the Sampler on a MIDI track");
  const MetaInstance* inst = s.device->metaAt("");
  const meta::DataPtr data = inst != nullptr ? inst->data : nullptr;
  const uint32_t sid = meta::samplerSample(data.get());
  const SampleRef* ref = sid != 0 ? findSample(p, SampleId{sid}) : nullptr;
  if (ref == nullptr) return invalid("the Sampler has no sample");
  std::vector<float> slices = meta::samplerSlices(data.get());
  std::erase_if(slices, [&](float f) { return !(f >= 0.0f) || f >= static_cast<float>(ref->frames); });
  std::sort(slices.begin(), slices.end());
  if (slices.empty()) return invalid("the Sampler has no slices");
  const meta::Type& t = meta::samplerType();
  const DeviceValue* warpSetting = s.device->setting("warp");
  const auto warp = static_cast<pq::dsp::AudioWarp>(
      std::lround(warpSetting != nullptr ? warpSetting->value : t.settings[meta::kSmpWarp].def));
  // Where slice frame f starts, in ticks after `at`: content beats (warp on: through the markers / sampleBpm), else the
  // seconds since the first slice through the tempo map from `at`.
  const std::vector<float> markers = meta::samplerMarkers(data.get());
  const dsp::WarpBeatLaw law(markers, 60.0 * ref->rate / std::max(1.0, metaParamValue(*s.device, "", t, meta::kSmpSampleBpm)));
  const TempoMap& tm = p.timeline->tempoMap;
  const double atSec = tm.ticksToSeconds(at);
  const double f0 = slices.front(), q0 = law.law.contentAt(f0);
  const auto tickOf = [&](double f) -> Ticks {
    if (warp != pq::dsp::AudioWarp::Off) return static_cast<Ticks>(std::llround((law.law.contentAt(f) - q0) * kPpq));
    return static_cast<Ticks>(std::llround(tm.secondsToTicks(atSec + (f - f0) / ref->rate))) - at;
  };
  const std::optional<TrackPath> path = findTrack(p, s.track->id);
  const DegreeKeyMap keys(path ? effectiveTuning(p, *path) : nullptr);
  CapturedClip clip;
  clip.track = s.track->id;
  clip.start = at;
  clip.name = "Slices";
  for (size_t i = 0; i < slices.size(); ++i) {
    const std::optional<int64_t> deg = keys.degreeOf(kSliceKey0 + static_cast<int64_t>(i));
    if (!deg) return invalid("the track's tuning maps no degree to key " + std::to_string(kSliceKey0 + static_cast<int64_t>(i)));
    const Ticks a = tickOf(slices[i]);
    const Ticks b = tickOf(i + 1 < slices.size() ? slices[i + 1] : static_cast<double>(ref->frames));
    Note n;
    n.start = a;
    n.length = std::max<Ticks>(1, b - a);
    n.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>(*deg), 0);
    n.id = ids.note();
    clip.notes.push_back(n);
  }
  clip.length = std::max<Ticks>(kPpq, clip.notes.back().start + clip.notes.back().length);
  Result<Edit> cap = captureClip(p, ids, std::span<const CapturedClip>(&clip, 1));
  if (!cap) return std::move(cap).error();
  Edit e = makeEdit("Slice to Notes");
  e.clips = cap->clips;
  e.tracks.push_back(s.track->id);
  for (Command& c : batchOf(*cap).commands) batchOf(e).commands.push_back(std::move(c));
  return e;
}

}  // namespace pq::doc::ops
