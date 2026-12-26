#include "pq/document/model.h"
#include "pq/document/circuit_places.h"
#include "pq/document/scan_count.h"

#include <algorithm>
#include <cmath>
#include <numeric>

#include "checks.h"
#include "pq/document/main_path.h"
#include "pq/document/modules_lanes.h"
#include "pq/tuning/mos_tuning.h"

namespace pq::doc {

namespace {

template <class T>
bool deepEq(const std::shared_ptr<const T>& a, const std::shared_ptr<const T>& b) noexcept {
  if (a == b) return true;
  if (!a || !b) return false;
  return *a == *b;
}

template <class T>
bool deepEqList(const std::vector<std::shared_ptr<const T>>& a, const std::vector<std::shared_ptr<const T>>& b) noexcept {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (!deepEq(a[i], b[i])) return false;
  return true;
}

bool regionEq(const std::optional<tuning::RegionHint>& a, const std::optional<tuning::RegionHint>& b) noexcept {
  if (a.has_value() != b.has_value()) return false;
  if (!a) return true;
  return a->perPeriodSize == b->perPeriodSize && a->lowCents == b->lowCents && a->highCents == b->highCents;
}

bool mosEq(const tuning::MosParams& a, const tuning::MosParams& b) noexcept {
  return a.generator == b.generator && a.n == b.n && a.period == b.period &&
         a.periodsPerEquave == b.periodsPerEquave && a.rotation == b.rotation && a.modmos == b.modmos &&
         a.genSequence == b.genSequence && a.octaveStretch == b.octaveStretch && regionEq(a.region, b.region);
}

const TuningDef* defOf(const Project& p, const TuningAssignment& a) noexcept {
  switch (a.mode) {
    case TuningMode::Main: {
      const TuningSlot* s = findTuning(p, a.main);
      return s ? &s->def : nullptr;
    }
    case TuningMode::Inherit:
      break;
  }
  return nullptr;
}

const std::vector<TrackPtr>& listOf(const Project& p, TrackList l) noexcept {
  return l == TrackList::Returns ? p.returns : p.tracks;
}

bool findIn(const std::vector<TrackPtr>& list, TrackId id, TrackPath& path, uint32_t level) noexcept {
  for (uint32_t i = 0; i < list.size(); ++i) {
    const Track& t = *list[i];
    path.index[level] = i;
    if (t.id == id) {
      path.depth = level + 1;
      return true;
    }
    if (!t.children.empty() && level + 1 < kMaxTrackDepth && findIn(t.children, id, path, level + 1)) return true;
  }
  return false;
}

}  // namespace

bool operator==(const TuningDef& a, const TuningDef& b) noexcept {
  if (a.referenceHz != b.referenceHz || a.system.index() != b.system.index()) return false;
  if (const auto* e = a.edo()) return *e == *b.edo();
  if (const auto* m = a.mos()) return mosEq(*m, *b.mos());
  return *a.scale() == *b.scale();
}

Result<tuning::Tuning> buildTuning(const TuningDef& def) {
  if (const tuning::Edo* e = def.edo()) return tuning::Tuning::make(*e, def.referenceHz);
  if (const tuning::MosParams* m = def.mos()) {
    Result<tuning::Mos> mos = tuning::Mos::make(*m);
    if (!mos) return std::move(mos).error();
    return tuning::Tuning::make(std::move(mos).value(), def.referenceHz);
  }
  const ScaleDef& sd = *def.scale();
  if (sd.scale.descriptionUtf8() != sd.scale.description)
    return Error{ErrorCode::InvalidArgument, "scale description must be valid UTF-8", {}};
  if (sd.mapping)
    if (Status k = tuning::validateKbm(*sd.mapping); !k) return std::move(k).error();
  Result<tuning::Scale> scale = tuning::Scale::make(sd.scale);
  if (!scale) return std::move(scale).error();
  return tuning::Tuning::make(std::move(scale).value(), def.referenceHz);
}

Result<TuningDef> makeScaleDef(tuning::ScalaScale scale, std::optional<tuning::KeyboardMapping> mapping,
                               double referenceHz) {
  scale.description = scale.descriptionUtf8();
  TuningDef d;
  d.referenceHz = referenceHz;
  if (mapping) {
    if (Status k = tuning::validateKbm(*mapping); !k) return std::move(k).error();
    Result<tuning::Scale> s = tuning::Scale::make(scale);
    if (!s) return std::move(s).error();
    Result<tuning::Tuning> t = tuning::makeScalaTuning(*s, *mapping);
    if (!t) return std::move(t).error();
    d.referenceHz = t->referenceHz();
  }
  d.system = ScaleDef{std::move(scale), std::move(mapping)};
  if (Result<tuning::Tuning> t = buildTuning(d); !t) return std::move(t).error();
  return d;
}

bool operator==(const TuningSlot& a, const TuningSlot& b) noexcept {
  return a.id == b.id && a.name == b.name && a.colour == b.colour && a.def == b.def;
}

bool operator==(const TuningAssignment& a, const TuningAssignment& b) noexcept {
  if (a.mode != b.mode) return false;
  switch (a.mode) {
    case TuningMode::Inherit: return true;
    case TuningMode::Main: return a.main == b.main;
  }
  return false;
}

bool isTrackParam(ParamKind k) noexcept {
  switch (k) {
    case ParamKind::TrackVolume:
    case ParamKind::TrackPan:
    case ParamKind::TrackMute:
    case ParamKind::TrackSolo:
    case ParamKind::TrackSend:
    case ParamKind::TrackArm:      // T6.1
    case ParamKind::TrackMonitor:  // T6.1
      return true;
    default:
      return false;
  }
}

bool isTuningParamKind(ParamKind k) noexcept {
  switch (k) {
    case ParamKind::TuningReference:
    case ParamKind::TuningEquave:
    case ParamKind::MosGenerator:
    case ParamKind::MosPeriod:
    case ParamKind::MosStretch:
      return true;
    default:
      return false;
  }
}

bool isGrooveParamKind(ParamKind k) noexcept {
  return k == ParamKind::GrooveHardness || k == ParamKind::GrooveSwing || k == ParamKind::GrooveMode;
}

// T4.18: device params and wire amounts are automatable too (lanes on the device's track).
bool isAutomatable(ParamKind k) noexcept {
  return k != ParamKind::TrackSolo && k != ParamKind::MetaParam && k != ParamKind::TrackArm &&  // TMM.3, T6.1
         k != ParamKind::TrackMonitor;
}  // TMM.3: not MetaParam (MM)

bool isAutomatable(const ParamRef& r) noexcept {
  if (!isAutomatable(r.kind)) return false;
  return true;
}

bool isDeviceParamKind(ParamKind k) noexcept {
  return k == ParamKind::DeviceParam || k == ParamKind::WireAmount;
}

uint32_t deviceParamHash(std::string_view name) noexcept {
  uint32_t h = 2166136261u;
  for (const char c : name) h = (h ^ static_cast<unsigned char>(c)) * 16777619u;
  return h;
}

ParamRef ParamRef::device(DeviceId d, std::string_view param) {
  return {ParamKind::DeviceParam, d.value, deviceParamHash(param)};
}

namespace {
const DeviceValue* findValue(const std::vector<DeviceValue>& v, std::string_view name) noexcept {
  const auto it = std::lower_bound(v.begin(), v.end(), name,
                                   [](const DeviceValue& a, std::string_view n) { return a.name < n; });
  return it != v.end() && it->name == name ? &*it : nullptr;
}
}  // namespace

const DeviceValue* Device::param(std::string_view key) const noexcept { return findValue(params, key); }
const DeviceValue* Device::setting(std::string_view key) const noexcept { return findValue(settings, key); }
const dsp::Curve* Device::curve(std::string_view param) const noexcept {  // GU.1
  const auto it = std::lower_bound(curves.begin(), curves.end(), param,
                                   [](const ControlCurve& a, std::string_view n) { return a.param < n; });
  return it != curves.end() && it->param == param ? it->curve.get() : nullptr;
}

// ---- Meta modules (TMM.3) --------------------------------------------------------------------------------------------
const DeviceValue* MetaInstance::param(std::string_view key) const noexcept { return findValue(params, key); }
const DeviceValue* MetaInstance::setting(std::string_view key) const noexcept { return findValue(settings, key); }

bool operator==(const MetaLaneData& a, const MetaLaneData& b) noexcept { return a.lane == b.lane && meta::dataEqual(a.data, b.data); }

const meta::DataValue* MetaInstance::laneRecord(uint32_t lane) const noexcept {
  const auto it = std::lower_bound(laneData.begin(), laneData.end(), lane, [](const MetaLaneData& e, uint32_t l) { return e.lane < l; });
  return it != laneData.end() && it->lane == lane ? it->data.get() : nullptr;
}

bool operator==(const MetaInstance& a, const MetaInstance& b) noexcept {
  return a.type == b.type && a.version == b.version && a.params == b.params && a.settings == b.settings &&
         meta::dataEqual(a.data, b.data) && a.laneValues == b.laneValues && a.laneData == b.laneData;
}

const MetaInstance* Device::metaAt(std::string_view path) const noexcept {
  if (!meta) return nullptr;
  const auto it = std::lower_bound(meta->begin(), meta->end(), path,
                                   [](const MetaEntry& e, std::string_view p) { return e.path < p; });
  return it != meta->end() && it->path == path ? &it->instance : nullptr;
}

// ---- TX.pan-laws ----

std::string_view panModeName(PanMode m) noexcept {
  switch (m) {
    case PanMode::Balance: return "Balance";
    case PanMode::ConstantPower: return "Constant Power (-3 dB)";
    case PanMode::Linear: return "Linear (-6 dB)";
    case PanMode::Stereo: return "True Stereo";
  }
  return "Balance";
}

std::string_view panModeShort(PanMode m) noexcept {
  switch (m) {
    case PanMode::Balance: return "BAL";
    case PanMode::ConstantPower: return "-3 dB";
    case PanMode::Linear: return "-6 dB";
    case PanMode::Stereo: return "STEREO";
  }
  return "BAL";
}

std::string_view panModeKey(PanMode m) noexcept {
  switch (m) {
    case PanMode::Balance: return "balance";
    case PanMode::ConstantPower: return "constantPower";
    case PanMode::Linear: return "linear";
    case PanMode::Stereo: return "stereo";
  }
  return "balance";
}

std::optional<PanMode> panModeFromKey(std::string_view key) noexcept {
  for (const PanMode m : kPanModes)
    if (panModeKey(m) == key) return m;
  return std::nullopt;
}

PanMatrix panMatrix(PanMode m, double p) noexcept {
  p = std::clamp(std::isnan(p) ? 0.0 : p, -1.0, 1.0);
  constexpr double kQuarterPi = 0.78539816339744830962, kHalfPi = 1.57079632679489661923;
  PanMatrix g;
  switch (m) {
    case PanMode::Balance:
      g.ll = std::min(1.0, 1.0 - p);
      g.rr = std::min(1.0, 1.0 + p);
      break;
    case PanMode::ConstantPower:
      g.ll = std::cos((p + 1.0) * kQuarterPi);
      g.rr = std::sin((p + 1.0) * kQuarterPi);
      break;
    case PanMode::Linear:
      g.ll = 0.5 * (1.0 - p);
      g.rr = 0.5 * (1.0 + p);
      break;
    case PanMode::Stereo: {
      const double a = std::max(p, 0.0) * kHalfPi, b = std::max(-p, 0.0) * kHalfPi;
      g.ll = std::cos(a);  // the left input: what stays left
      g.lr = std::sin(a);  //                 what moves right
      g.rr = std::cos(b);
      g.rl = std::sin(b);
      break;
    }
  }
  return g;
}

bool isMetaDevice(const Device& d) noexcept { return d.patch.starts_with(kMetaDevicePrefix); }

std::string_view metaDeviceType(const Device& d) noexcept {
  return isMetaDevice(d) ? std::string_view(d.patch).substr(kMetaDevicePrefix.size()) : std::string_view();
}

bool isGroupDevice(const Device& d) noexcept { return d.patch == kGroupDevice; }

bool isAtomDevice(const Device& d) noexcept {
  return d.patch.size() > kAtomDevicePrefix.size() && d.patch.starts_with(kAtomDevicePrefix);
}
std::string_view atomDeviceName(const Device& d) noexcept {
  return isAtomDevice(d) ? std::string_view(d.patch).substr(kAtomDevicePrefix.size()) : std::string_view();
}
bool isValueDevice(const Device& d) noexcept { return d.patch == kValueDevice; }
bool stereoValueBlock(const Device& d) noexcept {
  const DeviceValue* s = isValueDevice(d) ? d.setting(kValueStereoSetting) : nullptr;
  return s != nullptr && s->value == 1.0;
}
bool offAtZeroNow(const Device& d) noexcept {
  if (!isValueDevice(d)) return false;
  const DeviceValue* s = d.setting(kValueOffAtZeroSetting);
  const dsp::Curve* c = d.curve(kValueParam);
  if (s == nullptr || s->value != 1.0 || c == nullptr || c->step > 0.0 || c->output != dsp::CurveOutput::None) return false;
  const DeviceValue* pos = d.param(kValueParam);
  return dsp::evalCurve(*c, pos != nullptr ? pos->value : 0.0) == 0.0;
}

bool isGroupMixBlock(const Device& d) noexcept {
  if (!isValueDevice(d) || !d.group.valid()) return false;
  const DeviceValue* s = d.setting(kGroupMixSetting);
  return s != nullptr && s->value == 1.0;
}
DevicePtr makeGroupMixBlock(DeviceId id, DeviceId group, double position) {
  auto d = std::make_shared<Device>(*makeDevice(id, std::string(kValueDevice), DeviceKind::AudioEffect));
  d->name = "Mix";
  d->group = group;
  d->params = {DeviceValue{std::string(kValueParam), std::clamp(position, 0.0, 1.0)}};
  d->defaultPosition = d->params.front().value;
  dsp::Curve c = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 1.0);
  c.unit = dsp::CurveUnit::Percent;
  d->curves = {ControlCurve{std::string(kValueParam), c}};
  d->settings = {DeviceValue{std::string(kGroupMixSetting), 1.0}};
  return d;
}
bool groupMixFull(const Device& d) noexcept {
  if (!isGroupMixBlock(d)) return false;
  const dsp::Curve* c = d.curve(kValueParam);
  const DeviceValue* pos = d.param(kValueParam);
  return c != nullptr && dsp::evalCurve(*c, pos != nullptr ? pos->value : 0.0) == 1.0;
}
const Device* groupMixBlockOf(const Track& t, DeviceId group) noexcept {
  for (const DevicePtr& d : t.devices)
    if (d->group == group && isGroupMixBlock(*d)) return d.get();
  return nullptr;
}

bool rangedValueBlock(const Device& d) noexcept {
  if (!isValueDevice(d)) return false;
  const DeviceValue* r = d.setting(kValueRangedSetting);
  // BR22.I: a Matrix's Smear is one by its role: each lane's delay line is then as long as that lane can get (schedule.h
  // "maxDelayFrames"), not as the longest lane's.
  const DeviceValue* role = d.setting(kMatrixRoleSetting);
  const bool smear = role != nullptr && role->value == static_cast<double>(MatrixRole::Smear);
  if (!smear && (r == nullptr || r->value != 1.0)) return false;
  const dsp::Curve* c = d.curve(kValueParam);
  return c != nullptr && c->min < c->max && c->step <= 0.0 && c->mode == dsp::CurveMode::Clip && c->output == dsp::CurveOutput::None;
}

std::string_view valuePatchText() noexcept {
  // GU.2: one control as a signal. The range and law are the control's curve (Device::curves; declared: linear 0 … 1).
  // GU.4: the param declares no range (its declared curve is still linear 0 … 1: graph::declaredCurve's rule for an
  // unranged param), because the engine clamps a runtime param to its declared range: a value block whose curve runs
  // 0 … 20 kHz (a Phase Accumulator's frequency) or ±20000 (a VCA's) writes values its curve gives, beyond [0, 1].
  return "patch Value {\n"
         "  param value = 0\n"
         "  out   y     : real\n"
         "  y = value\n"
         "}\n";
}

// BR17.K: the bus nodes (model.h "Bus nodes").
bool isBusSendDevice(const Device& d) noexcept { return d.patch == kBusSendDevice; }
bool isBusReturnDevice(const Device& d) noexcept { return d.patch == kBusReturnDevice; }
bool isBusDevice(const Device& d) noexcept { return isBusSendDevice(d) || isBusReturnDevice(d); }
TrackId busOf(const Device& d) noexcept {
  if (!isBusDevice(d)) return {};
  const DeviceValue* s = d.setting(kBusSetting);
  if (s == nullptr || !(s->value >= 1.0) || s->value > 4294967295.0) return {};
  return TrackId{static_cast<uint32_t>(s->value)};
}
std::string_view busPatchText(bool send) noexcept {
  // The Send passes its input on; the Return outputs `from`, which the lowering wires from the bus (its main input `x`,
  // what a chain would feed it, is not read).
  return send ? "patch BusSend {\n"
                "  in    x   : audio global\n"
                "  in    bus : real const = 0\n"
                "  out   y   : audio global\n"
                "  y = x\n"
                "}\n"
              : "patch BusReturn {\n"
                "  in    x    : audio global\n"
                "  in    from : audio global = 0\n"
                "  in    bus  : real const = 0\n"
                "  out   y    : audio global\n"
                "  y = from\n"
                "}\n";
}

std::string_view groupPatchText() noexcept {
  // TX.groups: the In terminal is an output (`input` = x), the Out terminal an input (`output` → y). FD.2: no port
  // declares a width — a lane cable (any N) passes a group as a stereo or mono signal does; the chain after a group
  // treats what leaves it as "may be stereo" (lower.cpp chainWidthAfter), so it never packs an already stereo signal.
  return "patch Group {\n"
         "  in    x      : audio global\n"
         "  in    output : audio global\n"
         "  out   y      : audio global\n"
         "  out   input  : audio global\n"
         "  y = output\n"
         "  input = x\n"
         "}\n";
}

std::string groupInWidthPatchName(uint16_t width, bool voice) {
  return std::string(voice ? "GroupVoiceIn" : "GroupIn") + std::to_string(width);
}

std::string groupInWidthPatchText(uint16_t width, bool voice) {
  // FD.2: Group (GroupVoice) whose main input is BOUND to `width` channels: a cable of another width into it (but mono,
  // which broadcasts) is a width error of the compiler, blamed on that cable.
  const std::string poly = voice ? "" : " global";
  const std::string w = width == 1 ? std::string("mono") : width == 2 ? std::string("stereo") : "ch(" + std::to_string(width) + ")";
  return "patch " + groupInWidthPatchName(width, voice) + " {\n"
         "  in    x      : audio" + poly + " " + w + "\n"
         "  in    output : audio" + poly + "\n"
         "  out   y      : audio" + poly + "\n"
         "  out   input  : audio" + poly + "\n"
         "  y = output\n"
         "  input = x\n"
         "}\n";
}

std::string_view groupVoicePatchText() noexcept {
  // TX.groups-fix1: Group with no `global` bound — a per-voice signal passes both terminals per voice.
  return "patch GroupVoice {\n"
         "  in    x      : audio\n"
         "  in    output : audio\n"
         "  out   y      : audio\n"
         "  out   input  : audio\n"
         "  y = output\n"
         "  input = x\n"
         "}\n";
}

std::string_view groupNotesPatchText() noexcept {
  // TX.groups-fix1: at the note source the In terminal carries the note, read by the meaning of the input it reaches
  // (meta::Reads, as a chain input there reads it): `input` the frequency (voice.hz: inside a subcircuit the tuned
  // pitch), `phase` the phase (phasor(voice.hz), 0 at note-on). An unread output costs nothing (the compiler drops it).
  return "patch GroupNotes {\n"
         "  in    output : audio\n"
         "  out   y      : audio\n"
         "  out   input  : audio mono\n"
         "  out   phase  : audio mono\n"
         "  y = output\n"
         "  input = voice.hz\n"
         "  phase = phasor(voice.hz)\n"
         "}\n";
}

std::vector<const Device*> groupMembers(const std::vector<DevicePtr>& list, DeviceId group) {
  std::vector<const Device*> out;
  if (!group.valid()) return out;
  for (const DevicePtr& d : list)
    if (d && d->group == group) out.push_back(d.get());
  return out;
}

namespace {
const Device* inList(const std::vector<DevicePtr>& list, DeviceId id) noexcept {
  for (const DevicePtr& d : list)
    if (d && d->id == id) return d.get();
  return nullptr;
}
}  // namespace

bool groupContains(const std::vector<DevicePtr>& list, DeviceId group, DeviceId d) noexcept {
  if (!group.valid()) return false;
  const Device* at = inList(list, d);
  for (uint32_t step = 0; at != nullptr && at->group.valid() && step < kMaxGroupDepth; ++step) {
    if (at->group == group) return true;
    at = inList(list, at->group);
  }
  return false;
}

DeviceIndex::DeviceIndex(const std::vector<DevicePtr>& list) {
  map_.reserve(list.size());
  for (const DevicePtr& d : list)
    if (d) map_.emplace(d->id.value, d.get());
}

void DeviceIndex::add(const Device& d) { map_.emplace(d.id.value, &d); }

const Device* DeviceIndex::find(DeviceId id) const noexcept {
  const auto it = map_.find(id.value);
  return it != map_.end() ? it->second : nullptr;
}

bool DeviceIndex::contains(DeviceId group, const Device& d) const noexcept {
  if (!group.valid()) return false;
  const Device* at = &d;
  for (uint32_t step = 0; at != nullptr && at->group.valid() && step < kMaxGroupDepth; ++step) {
    if (at->group == group) return true;
    at = find(at->group);
  }
  return false;
}

// FD.8: one index of the list instead of a walk of it per member and level (a 1500-block Reverb: 2 million steps a
// call, and a caller per panel).
std::vector<const Device*> groupMembersDeep(const std::vector<DevicePtr>& list, DeviceId group) {
  std::vector<const Device*> out;
  if (!group.valid()) return out;
  // A list without a member of anything named `group` at the first level has none deeper either.
  bool any = false;
  for (const DevicePtr& d : list) any = any || (d && d->group == group);
  if (!any) return out;
  const DeviceIndex index(list);
  for (const DevicePtr& d : list)
    if (d && d->group.valid() && (d->group == group || index.contains(group, *d))) out.push_back(d.get());
  return out;
}

DeviceId outermostGroup(const std::vector<DevicePtr>& list, DeviceId d) noexcept {
  DeviceId out;
  const Device* at = inList(list, d);
  for (uint32_t step = 0; at != nullptr && at->group.valid() && step < kMaxGroupDepth; ++step) {
    out = at->group;
    at = inList(list, at->group);
  }
  return out;
}

WireContainer wireContainer(const Project& p, const Wire& w) noexcept {
  WireContainer out;
  if (w.toMixer()) {
    out.track = w.mixer;
    return out;
  }
  const DeviceLoc to = findDevice(p, w.to);
  if (to.track == nullptr) return out;
  out.track = to.track->id;
  if (w.fromNoteSource()) return out;
  const DeviceLoc from = findDevice(p, w.from);
  if (from.track != to.track) return out;
  auto endGroup = [](const Device& d, bool terminal) { return terminal && isGroupDevice(d) ? d.id : d.group; };
  const DeviceId target = endGroup(*to.device, w.param == kGroupOutPort);
  if (!target.valid()) return out;
  // The innermost group around the source's end that holds the target's end too (the walk outward is bounded as
  // outermostGroup's is).
  const std::vector<DevicePtr>& list = to.track->devices;
  DeviceId g = endGroup(*from.device, w.port == kGroupInPort);
  for (uint32_t step = 0; g.valid() && step <= kMaxGroupDepth; ++step) {
    if (g == target || groupContains(list, g, target)) {
      out.group = g;
      return out;
    }
    const Device* at = inList(list, g);
    if (at == nullptr) break;
    g = at->group;
  }
  return out;
}

// MX.5 (model.h Wire::normal).
namespace {
bool mainPortName(std::string_view p) noexcept { return p == kMainPort || p == "x"; }
bool unfedGroupIn(const Project& p, DeviceId g, uint32_t depth) {
  if (depth > kMaxGroupDepth) return false;
  for (const Wire& o : wiresOf(p)) {
    if (o.toMixer() || o.toRecordInput() || o.to != g || !mainPortName(o.param)) continue;
    if (o.fromNoteSource() || o.fromMixerOut() || o.port != kGroupInPort) return false;
    const Device* d = findDevice(p, o.from).device;
    if (d == nullptr || !isGroupDevice(*d) || !unfedGroupIn(p, o.from, depth + 1)) return false;
  }
  return true;
}
}  // namespace

bool normalOverridden(const Project& p, const Wire& w) {
  if (!w.normal || w.toMixer() || w.toRecordInput()) return false;
  const Device* t = findDevice(p, w.to).device;
  const bool group = t != nullptr && isGroupDevice(*t);
  auto same = [&](const std::string& param) { return param == w.param || (group && mainPortName(param) && mainPortName(w.param)); };
  for (const Wire& o : wiresOf(p)) {
    if (o.normal || o.toMixer() || o.toRecordInput() || o.to != w.to || !same(o.param)) continue;
    if (!o.fromNoteSource() && !o.fromMixerOut() && o.port == kGroupInPort) {
      const Device* d = findDevice(p, o.from).device;
      if (d != nullptr && isGroupDevice(*d) && unfedGroupIn(p, o.from, 0)) continue;  // carries nothing
    }
    return true;
  }
  return false;
}

ParamRef ParamRef::metaParam(DeviceId d, std::string_view path, std::string_view param) {
  std::string key(path);
  key += '.';
  key += param;
  return {ParamKind::MetaParam, d.value, deviceParamHash(key)};
}

DevicePtr makeDevice(DeviceId id, std::string patch, DeviceKind kind) {
  auto d = std::make_shared<Device>();
  d->id = id;
  d->patch = std::move(patch);
  d->kind = kind;
  return d;
}


DevicePtr makeGroup(DeviceId id) { return makeDevice(id, std::string(kGroupDevice), DeviceKind::AudioEffect); }

GroupPolyphony groupPolyphony(const Device& g) noexcept {
  GroupPolyphony p;
  p.voices = kDefaultGroupVoices;  // BR22.C: absent, a new instrument group's (what its Voices control shows)
  auto val = [&](std::string_view n) -> const DeviceValue* { return g.setting(n); };
  if (const DeviceValue* v = val(kGroupVoices); v != nullptr && std::isfinite(v->value))
    p.voices = static_cast<uint32_t>(std::clamp(std::round(v->value), 1.0, 128.0));
  if (const DeviceValue* v = val(kGroupMono)) p.mono = v->value >= 0.5;
  if (const DeviceValue* v = val(kGroupLegato)) p.legato = v->value >= 0.5;
  if (const DeviceValue* v = val(kGroupGlide); v != nullptr && std::isfinite(v->value)) p.glide = std::max(v->value, 0.0);
  if (const DeviceValue* v = val(kGroupSteal); v != nullptr && std::isfinite(v->value))
    p.steal = static_cast<GroupSteal>(std::clamp(static_cast<int>(std::lround(v->value)), 0, 2));
  return p;
}

uint32_t groupOversampleFactor(const Device& g) noexcept {
  if (!isGroupDevice(g)) return 1;
  const DeviceValue* v = g.setting(kGroupOversample);
  if (v == nullptr || !std::isfinite(v->value)) return 1;
  return 1u << static_cast<uint32_t>(std::clamp(std::lround(v->value), 0l, static_cast<long>(kMaxGroupOversample)));
}

double groupOversampleLatency(uint32_t factor) noexcept {
  // pq/dsp/oversample.h (tests/dsp/test_oversample.cpp measures these): up + down at DC, base-rate samples.
  switch (factor) {
    case 2: return 3.62;
    case 4: return 4.74;
    case 8: return 5.17;
    case 16: return 5.31;
    default: return 0.0;
  }
}

DevicePtr makeInstrumentGroup(DeviceId id) {
  auto d = std::make_shared<Device>(*makeGroup(id));
  // (sorted by name: Device::settings)
  d->settings = {DeviceValue{std::string(kGroupGlide), 0.0}, DeviceValue{std::string(kGroupSteal), 0.0},
                 DeviceValue{std::string(kGroupVoices), static_cast<double>(kDefaultGroupVoices)}};
  return d;
}

namespace {

bool shallowDeviceEq(const Device& a, const Device& b) noexcept {
  return a.id == b.id && a.patch == b.patch && a.kind == b.kind && a.active == b.active && a.params == b.params &&
         a.settings == b.settings && a.name == b.name &&
         deepEq(a.meta, b.meta) &&  // TMM.3 (an empty map is always null: the commands keep it so)
         a.group == b.group &&            // TX.groups
         a.curves == b.curves &&          // GU.1
         deepEq(a.panel, b.panel) &&      // GU.3
         a.defaultPosition == b.defaultPosition &&  // TX.reset-default
         a.editorW == b.editorW && a.editorH == b.editorH &&  // PB.5
         a.configured == b.configured &&                     // PB.7
         a.module == b.module &&                             // RD.1
         a.preset == b.preset &&                             // PS.1
         deepEq(a.plugin, b.plugin);                // VP.4
}

}  // namespace

bool operator==(const Device& a, const Device& b) noexcept { return shallowDeviceEq(a, b); }

namespace {
// What a curve says, byte for byte (its padding and the points past `segments` say nothing; -0.0 is not 0.0: a file keeps it).
std::string curveKey(const dsp::Curve& c) {
  std::string k;
  const auto put = [&k](auto v) { k.append(reinterpret_cast<const char*>(&v), sizeof v); };
  put(c.min), put(c.max), put(c.step), put(c.presetArg);
  put(c.unit), put(c.digits), put(c.mode), put(c.output), put(c.preset), put(c.segments);
  const size_t n = std::min<size_t>(c.segments, dsp::kMaxCurveSegments);
  for (size_t i = 0; i <= n; ++i) put(c.points[i].t), put(c.points[i].y), put(c.points[i].detent);
  for (size_t i = 0; i < n; ++i) put(c.shapes[i].shape), put(c.shapes[i].bend);
  return k;
}
}  // namespace

CurvePtr CurveTable::shared(const dsp::Curve& c) {
  CurvePtr& at = curves_[curveKey(c)];
  if (!at) at = std::make_shared<const dsp::Curve>(c);
  return at;
}
DevicePtr CurveTable::shared(DevicePtr d) {
  std::shared_ptr<Device> copy;
  for (size_t i = 0; d && i < d->curves.size(); ++i) {
    const CurvePtr& own = d->curves[i].curve;
    if (!own) continue;
    CurvePtr& at = curves_[curveKey(*own)];
    if (!at) at = own;
    if (at == own) continue;
    if (!copy) copy = std::make_shared<Device>(*d);
    copy->curves[i].curve = at;
  }
  return copy ? DevicePtr(std::move(copy)) : d;
}

const PluginParamRef* PluginRef::param(uint32_t id) const noexcept {
  detail::countScan(Scan::PluginParams);
  for (const PluginParamRef& p : params)
    if (p.id == id) return &p;
  return nullptr;
}

const std::vector<DevicePtr>& DeviceLoc::list() const noexcept {
  static const std::vector<DevicePtr> kNone;
  return track != nullptr ? track->devices : kNone;
}

namespace {
thread_local uint64_t indexSteps = 0;  // deviceIndexSteps()
}

int32_t Track::deviceIndex(DeviceId device) const noexcept {
  const auto at = std::find_if(devices.begin(), devices.end(), [&](const DevicePtr& d) { return d->id == device; });
  const auto i = static_cast<size_t>(at - devices.begin());
  indexSteps += i + (at != devices.end() ? 1 : 0);
  return at != devices.end() ? static_cast<int32_t>(i) : -1;
}

uint64_t deviceIndexSteps() noexcept { return indexSteps; }

ParamRange paramRange(ParamKind k) noexcept {
  switch (k) {
    case ParamKind::TrackVolume:
    case ParamKind::TrackSend:
      return {kMinVolumeDb, kMaxVolumeDb};
    case ParamKind::TrackPan: return {-1.0, 1.0};
    case ParamKind::TrackMute:
    case ParamKind::TrackSolo:
      return {0.0, 1.0};
    case ParamKind::TuningReference: return {1.0, 20000.0};
    case ParamKind::TuningEquave: return {1.0, 12000.0};
    case ParamKind::MosGenerator: return {-12000.0, 12000.0};
    case ParamKind::MosPeriod: return {1.0, 12000.0};
    case ParamKind::MosStretch: return {-1199.0, 1200.0};
    case ParamKind::DeviceParam: return {-1e30, 1e30};  // the device patch's own range applies (DeviceCatalog)
    case ParamKind::WireAmount: return {-1.0, 1.0};
    case ParamKind::MetaParam: return {-1e30, 1e30};  // TMM.3: the meta type's own range applies
    case ParamKind::TrackArm: return {0.0, 1.0};       // T6.1
    case ParamKind::TrackMonitor: return {0.0, 2.0};   // T6.1: MonitorMode
    case ParamKind::GrooveHardness:                    // GL.7
    case ParamKind::GrooveSwing: return {-1.0, 1.0};
    case ParamKind::GrooveMode: return {0.0, static_cast<double>(kMaxFigure - 1)};
  }
  return {};
}

ParamRange paramRange(const ParamRef& r) noexcept {
  return paramRange(r.kind);
}

bool operator==(const AutomationLane& a, const AutomationLane& b) noexcept {
  return a.id == b.id && a.param == b.param && a.points == b.points && a.paramName == b.paramName;
}

bool operator==(const NoteClip& a, const NoteClip& b) noexcept {
  return a.id == b.id && a.name == b.name && a.colour == b.colour && a.start == b.start && a.length == b.length &&
         a.contentStart == b.contentStart && a.loop == b.loop && a.signature == b.signature &&
         a.tuning == b.tuning && a.active == b.active && a.mode == b.mode && a.fundamental == b.fundamental &&
         a.notes == b.notes &&
         (a.groups == b.groups || std::ranges::equal(jiGroupsOf(a), jiGroupsOf(b))) &&
         (a.written == b.written || std::ranges::equal(notesWrittenOf(a), notesWrittenOf(b))) &&
         (a.curves == b.curves || std::ranges::equal(noteCurvesOf(a), noteCurvesOf(b))) &&
         (a.converted == b.converted || std::ranges::equal(notesConvertedOf(a), notesConvertedOf(b)));
}

std::span<const JiGroup> jiGroupsOf(const NoteClip& c) noexcept {
  return c.groups ? std::span<const JiGroup>(*c.groups) : std::span<const JiGroup>();
}
std::span<const NoteWritten> notesWrittenOf(const NoteClip& c) noexcept {
  return c.written ? std::span<const NoteWritten>(*c.written) : std::span<const NoteWritten>();
}
std::span<const NoteCurves> noteCurvesOf(const NoteClip& c) noexcept {
  return c.curves ? std::span<const NoteCurves>(*c.curves) : std::span<const NoteCurves>();
}
const JiGroup* findJiGroup(const NoteClip& c, JiGroupId id) noexcept {
  const std::span<const JiGroup> v = jiGroupsOf(c);
  const auto it = std::lower_bound(v.begin(), v.end(), id, [](const JiGroup& o, JiGroupId x) { return o.id < x; });
  return it != v.end() && it->id == id ? &*it : nullptr;
}
const JiGroup* findJiGroupByAnchor(const NoteClip& c, NoteId anchor) noexcept {
  if (!anchor.valid()) return nullptr;
  for (const JiGroup& g : jiGroupsOf(c))
    if (g.anchor == anchor) return &g;
  return nullptr;
}
const NoteWritten* findNoteWritten(const NoteClip& c, NoteId note) noexcept {
  const std::span<const NoteWritten> v = notesWrittenOf(c);
  const auto it = std::lower_bound(v.begin(), v.end(), note, [](const NoteWritten& o, NoteId x) { return o.note < x; });
  return it != v.end() && it->note == note ? &*it : nullptr;
}
std::span<const NoteConverted> notesConvertedOf(const NoteClip& c) noexcept {
  return c.converted ? std::span<const NoteConverted>(*c.converted) : std::span<const NoteConverted>();
}
const NoteConverted* findNoteConverted(const NoteClip& c, NoteId note) noexcept {
  const std::span<const NoteConverted> v = notesConvertedOf(c);
  const auto it = std::lower_bound(v.begin(), v.end(), note, [](const NoteConverted& o, NoteId x) { return o.note < x; });
  return it != v.end() && it->note == note ? &*it : nullptr;
}
const NoteCurves* findNoteCurves(const NoteClip& c, NoteId note) noexcept {
  const std::span<const NoteCurves> v = noteCurvesOf(c);
  const auto it = std::lower_bound(v.begin(), v.end(), note, [](const NoteCurves& o, NoteId x) { return o.note < x; });
  return it != v.end() && it->note == note ? &*it : nullptr;
}
NoteId noteAnchorOf(const tuning::PitchId& p) noexcept {
  return p.kind() == tuning::PitchKind::Ratio && p.anchorKind() == tuning::AnchorKind::Note ? NoteId{p.anchorId()} : NoteId{};
}
const JiGroup* jiGroupOfNote(const NoteClip& c, const Note& n) noexcept {
  if (!c.groups) return nullptr;
  if (const JiGroup* g = findJiGroupByAnchor(c, n.id)) return g;
  return findJiGroupByAnchor(c, noteAnchorOf(n.pitch));
}
bool plainPitch(const tuning::PitchId& p) noexcept {
  return p.kind() == tuning::PitchKind::Degree || p.kind() == tuning::PitchKind::Cents ||
         (p.kind() == tuning::PitchKind::Ratio && p.anchorKind() == tuning::AnchorKind::Reference);
}

NoteClip withNotes(const NoteClip& c, NoteSeq notes) {
  NoteClip n;
  n.id = c.id;
  n.name = c.name;
  n.colour = c.colour;
  n.start = c.start;
  n.length = c.length;
  n.contentStart = c.contentStart;
  n.loop = c.loop;
  n.signature = c.signature;
  n.tuning = c.tuning;
  n.active = c.active;
  n.mode = c.mode;
  n.fundamental = c.fundamental;
  n.notes = std::move(notes);
  n.groups = c.groups;
  n.written = c.written;
  n.curves = c.curves;
  n.converted = c.converted;
  return n;
}

int64_t lcmCapped(int64_t a, int64_t b, int64_t cap) noexcept {  // RT-safe
  if (a < 1 || b < 1) return -1;
  const int64_t x = a / std::gcd(a, b);  // lcm = x · b
  return x > cap / b ? -1 : x * b;
}

double glideShapeValue(const GlideShape& shape, double u) noexcept {  // RT-safe
  u = std::clamp(u, 0.0, 1.0);
  switch (shape.kind) {
    case GlideShape::LogLinear: return u;
    case GlideShape::SCurve: return u * u * (3.0 - 2.0 * u);
    case GlideShape::Bezier: {
      // x(p) = 3(1−p)²p·x1 + 3(1−p)p²·x2 + p³ is monotonic for x1, x2 ∈ [0, 1]: solve x(p) = u (Newton, then
      // bisection where the slope is too flat), then y(p).
      const double x1 = shape.x1, x2 = shape.x2, y1 = shape.y1, y2 = shape.y2;
      const double cx = 3.0 * x1, bx = 3.0 * (x2 - x1) - cx, ax = 1.0 - cx - bx;
      const double cy = 3.0 * y1, by = 3.0 * (y2 - y1) - cy, ay = 1.0 - cy - by;
      auto x = [&](double p) { return ((ax * p + bx) * p + cx) * p; };
      double p = u;
      bool solved = false;
      for (int i = 0; i < 8; ++i) {
        const double err = x(p) - u;
        if (std::abs(err) < 1e-12) {
          solved = true;
          break;
        }
        const double d = (3.0 * ax * p + 2.0 * bx) * p + cx;
        if (std::abs(d) < 1e-9) break;
        p -= err / d;
      }
      if (!solved || !(p >= 0.0 && p <= 1.0)) {
        double lo = 0.0, hi = 1.0;
        p = u;
        for (int i = 0; i < 60; ++i) {
          const double v = x(p);
          if (std::abs(v - u) < 1e-13) break;
          if (v < u) lo = p;
          else hi = p;
          p = 0.5 * (lo + hi);
        }
      }
      return ((ay * p + by) * p + cy) * p;
    }
  }
  return u;
}

double glideShapeTurn(const GlideShape& shape) noexcept {  // RT-safe
  if (shape.kind != GlideShape::Bezier) return 0.5;
  // s is monotonic for the shapes the roll makes; for one with overshoot this finds a crossing of 1/2.
  double lo = 0.0, hi = 1.0;
  for (int i = 0; i < 32; ++i) {
    const double m = 0.5 * (lo + hi);
    if (glideShapeValue(shape, m) < 0.5) lo = m;
    else hi = m;
  }
  return 0.5 * (lo + hi);
}

GlideShape glideShapeTurningAt(double u) noexcept {  // RT-safe
  u = std::clamp(std::isfinite(u) ? u : 0.5, kMinGlideTurn, 1.0 - kMinGlideTurn);
  // y(p) = 3p² − 2p³ is 1/2 at p = 1/2, where x = 3/8 · (x1 + x2) + 1/8.
  const double s = (u - 0.125) / 0.375;  // x1 + x2, in (0, 2)
  constexpr double a = 0.42, b = 0.58;   // the default handles (s = 1)
  GlideShape g;
  g.kind = GlideShape::Bezier;
  g.x1 = static_cast<float>(s <= 1.0 ? a * s : a + b * (s - 1.0));
  g.x2 = static_cast<float>(s <= 1.0 ? b * s : b + a * (s - 1.0));
  g.y1 = 0.0f;
  g.y2 = 1.0f;
  return g;
}

std::span<const JiWarp> effectiveJiWarps(const JiGroup& g) noexcept {  // RT-safe
  // Written from the earliest tick a note can start at in group ticks on: written throughout.
  static const JiWarp kUntuned[1] = {JiWarp{-kMaxTicks, 0, GlideShape{}, false}};
  return g.tuned ? std::span<const JiWarp>(g.warps) : std::span<const JiWarp>(kUntuned);
}

double jiWarpWritten(std::span<const JiWarp> warps, double tick, bool before) noexcept {  // RT-safe
  if (warps.empty()) return 0.0;
  // The last warp that has begun at `tick` (before: strictly before it).
  const auto it = before ? std::lower_bound(warps.begin(), warps.end(), tick,
                                            [](const JiWarp& w, double t) noexcept { return static_cast<double>(w.at) < t; })
                         : std::upper_bound(warps.begin(), warps.end(), tick,
                                            [](double t, const JiWarp& w) noexcept { return t < static_cast<double>(w.at); });
  if (it == warps.begin()) return warps.front().toJi ? 1.0 : 0.0;  // before the first: where it comes from
  const JiWarp& w = *(it - 1);
  const double into = tick - static_cast<double>(w.at);
  // Exactly 0 / 1 outside the glide, so a held state costs no pitch arithmetic (identities stay exact there).
  const double s = w.glide <= 0 || into >= static_cast<double>(w.glide) ? 1.0
                   : into <= 0.0 ? 0.0 : glideShapeValue(w.shape, into / static_cast<double>(w.glide));
  return w.toJi ? 1.0 - s : s;
}

namespace {
// m of a group (model.h "JI groups"): one pass over the notes; `each` sees every member.
template <class Each>
std::optional<GroupFundamental> deriveGroup(const NoteClip& c, const JiGroup& g, Each&& each) {
  if (g.index < 1 || c.notes.findById(g.anchor) == nullptr) return std::nullopt;
  const int64_t N = g.index;
  int64_t m = 1;
  for (const Note& n : c.notes) {
    if (noteAnchorOf(n.pitch) != g.anchor || n.id == g.anchor) continue;
    const tuning::Rational q = n.pitch.ratio();  // n/d reduced: harmonic N·m·n/d
    if (q.isPositive()) {
      const int64_t need = q.den() / std::gcd(q.den(), N);  // gcd(d, N·n) = gcd(d, N)
      const int64_t next = lcmCapped(m, need, kMaxFundamentalDenominator / N);
      if (next > 0) m = next;  // too fine for any numbering: left unnumbered
    }
    each(n);
  }
  return GroupFundamental{N * m, tuning::Rational(1, N * m)};
}
}  // namespace

std::optional<GroupFundamental> groupFundamental(const NoteClip& c, const JiGroup& g) noexcept {
  return deriveGroup(c, g, [](const Note&) noexcept {});
}

std::optional<GroupHarmonics> groupHarmonics(const NoteClip& c, const JiGroup& g) {
  GroupHarmonics out;
  const std::optional<GroupFundamental> f =
      deriveGroup(c, g, [&](const Note& n) { out.members.push_back(GroupMember{n.id, n.pitch.ratio(), 0}); });
  if (!f) return std::nullopt;
  out.anchor = f->anchor;
  out.fundamental = f->fundamental;
  out.proportion.reserve(out.members.size() + 1);
  out.proportion.push_back(out.anchor);
  for (GroupMember& mb : out.members) {
    const std::optional<tuning::Rational> h = tuning::mul(tuning::Rational(out.anchor), mb.ratio);
    if (h && h->den() == 1 && h->num() >= 1) {
      mb.harmonic = h->num();
      out.proportion.push_back(mb.harmonic);
    }
  }
  std::sort(out.proportion.begin(), out.proportion.end());
  out.proportion.erase(std::unique(out.proportion.begin(), out.proportion.end()), out.proportion.end());
  return out;
}

std::optional<GroupSpan> groupSpan(const NoteClip& c, const JiGroup& g) noexcept {
  bool any = false, anchor = false;
  GroupSpan s;
  for (const Note& n : c.notes) {
    const bool isAnchor = n.id == g.anchor;
    if (!isAnchor && noteAnchorOf(n.pitch) != g.anchor) continue;
    anchor = anchor || isAnchor;
    if (isAnchor) s.origin = n.start;
    const Ticks end = n.start + std::max<Ticks>(n.length, 1);
    s.start = any ? std::min(s.start, n.start) : n.start;
    s.end = any ? std::max(s.end, end) : end;
    any = true;
  }
  return anchor ? std::optional<GroupSpan>(s) : std::nullopt;
}

std::optional<tuning::Rational> virtualFundamental(const NoteClip& c, int64_t own) {
  auto isRefRatio = [](const Note& n) {
    return n.pitch.kind() == tuning::PitchKind::Ratio && n.pitch.anchorKind() == tuning::AnchorKind::Reference;
  };
  int64_t D = 0;  // −1: too fine
  auto join = [&D](int64_t d) {
    if (D < 0 || d == 0) return;
    D = d < 0 ? -1 : (D ? lcmCapped(D, d, kMaxFundamentalDenominator) : d);
    if (D > kMaxFundamentalDenominator) D = -1;
  };
  const std::vector<HarmonicStep>& steps = c.fundamental.steps;
  if (own == kComputeOwnDenominators || !steps.empty()) {
    // One pass: own denominators (unless given) and the steps still in force.
    if (own != kComputeOwnDenominators) join(own);
    for (const Note& n : c.notes) {
      if (!isRefRatio(n)) continue;
      const tuning::Rational r = n.pitch.ratio();
      if (own == kComputeOwnDenominators) join(r.den());
      if (steps.empty()) continue;
      const auto it = std::lower_bound(steps.begin(), steps.end(), n.id,
                                       [](const HarmonicStep& s, NoteId id) { return s.note.value < id.value; });
      if (it != steps.end() && it->note == n.id && it->ratio == r) join(it->denominator);
    }
  } else {
    join(own);
  }
  if (D <= 0) return std::nullopt;
  return tuning::Rational(1, D);
}

namespace {
bool sameSlots(const std::vector<ClipSlot>& a, const std::vector<ClipSlot>& b) noexcept {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (a[i].id != b[i].id || a[i].take != b[i].take || !deepEq(a[i].clip, b[i].clip) || !deepEq(a[i].audio, b[i].audio))
      return false;
  return true;
}
}  // namespace

bool operator==(const TakeLane& a, const TakeLane& b) noexcept {
  return a.id == b.id && a.name == b.name && sameSlots(a.clips, b.clips);
}

bool operator==(const Track& a, const Track& b) noexcept {
  if (a.id != b.id || a.kind != b.kind || a.name != b.name || a.colour != b.colour || !(a.tuning == b.tuning) || !(a.groove == b.groove) ||
      !(a.mixer == b.mixer) || a.active != b.active || a.frozen != b.frozen || a.noteInput != b.noteInput ||
      a.auditionTake != b.auditionTake)
    return false;
  if (!deepEqList(a.children, b.children) || !deepEqList(a.lanes, b.lanes) || !deepEqList(a.devices, b.devices) ||
      !deepEqList(a.takes, b.takes))
    return false;
  return sameSlots(a.clips, b.clips);
}

bool ownedByFrozen(const Track& t, const Wire& w) noexcept {
  const bool from = w.fromNoteSource() ? w.noteSource == t.id : t.deviceIndex(w.from) >= 0;
  return from && (w.toMixer() ? w.mixer == t.id : t.deviceIndex(w.to) >= 0);
}

bool sameFrozenContent(const Track& a, const Track& b) noexcept {
  if (&a == &b) return true;
  if (a.kind != b.kind || a.auditionTake != b.auditionTake || !deepEqList(a.devices, b.devices) ||
      !deepEqList(a.takes, b.takes) || !sameSlots(a.clips, b.clips))
    return false;
  // Device lanes (in their order among the track's lanes; mixer lanes may change freely).
  auto next = [](const std::vector<LanePtr>& v, size_t i) {
    while (i < v.size() && !isDeviceParamKind(v[i]->param.kind)) ++i;
    return i;
  };
  size_t i = next(a.lanes, 0), j = next(b.lanes, 0);
  for (; i < a.lanes.size() && j < b.lanes.size(); i = next(a.lanes, i + 1), j = next(b.lanes, j + 1))
    if (!deepEq(a.lanes[i], b.lanes[j])) return false;
  return i == a.lanes.size() && j == b.lanes.size();
}

const TakeLane* Track::takeLane(LaneId lane) const noexcept {
  const int32_t i = takeIndex(lane);
  return i < 0 ? nullptr : takes[static_cast<size_t>(i)].get();
}

int32_t Track::takeIndex(LaneId lane) const noexcept {
  if (!lane.valid()) return -1;
  for (size_t i = 0; i < takes.size(); ++i)
    if (takes[i]->id == lane) return static_cast<int32_t>(i);
  return -1;
}

const std::vector<ClipSlot>& playedClips(const Track& t) noexcept {
  if (const TakeLane* l = t.takeLane(t.auditionTake)) return l->clips;
  return t.clips;
}

GrooveSlot defaultMasterGroove() {
  GrooveSlot g;
  g.id = kMasterGrooveId;
  g.name = "Master";
  g.colour = Colour{0xD6A85E};
  g.enabled = false;
  return g;
}

Track makeTrack(TrackId id, TrackKind kind, std::string name) {
  Track t;
  t.id = id;
  t.kind = kind;
  t.name = std::move(name);
  return t;
}

bool operator==(const Timeline& a, const Timeline& b) noexcept {
  if (a.tempo.size() != b.tempo.size() || a.signatures.size() != b.signatures.size()) return false;
  for (size_t i = 0; i < a.tempo.size(); ++i)
    if (a.tempo[i].tick != b.tempo[i].tick || a.tempo[i].bpm != b.tempo[i].bpm || a.tempo[i].curve != b.tempo[i].curve)
      return false;
  for (size_t i = 0; i < a.signatures.size(); ++i)
    if (a.signatures[i].bar != b.signatures[i].bar || !(a.signatures[i].sig == b.signatures[i].sig)) return false;
  return true;  // the maps are functions of the points
}

bool validLoopOversample(uint32_t factor) noexcept {  // OS.1
  for (const uint8_t f : kLoopOversampleChoices)
    if (factor == f) return true;
  return false;
}

bool operator==(const Project& a, const Project& b) noexcept {
  if (&a == &b) return true;
  return deepEq(a.timeline, b.timeline) && deepEq(a.locators, b.locators) && a.loop == b.loop &&
         (a.tunings == b.tunings || (a.tunings && b.tunings && deepEqList(*a.tunings, *b.tunings))) &&
         a.defaultTuning == b.defaultTuning &&
         (a.grooves == b.grooves || (a.grooves && b.grooves && deepEqList(*a.grooves, *b.grooves))) &&
         a.masterGroove == b.masterGroove &&
         deepEqList(a.tracks, b.tracks) && deepEqList(a.returns, b.returns) && deepEq(a.master, b.master) &&
         (a.wires == b.wires || wiresOf(a) == wiresOf(b)) && (a.samples == b.samples || samplesOf(a) == samplesOf(b)) &&
         a.punch == b.punch && a.record == b.record && a.mtsEspSource == b.mtsEspSource && a.lockEnvelopes == b.lockEnvelopes &&
         a.loopOversample == b.loopOversample && deepEq(a.circuitPlaces, b.circuitPlaces) &&
         (a.controlMappings == b.controlMappings || controlMappingsOf(a) == controlMappingsOf(b));
}

const ControlMappingList& controlMappingsOf(const Project& p) noexcept {  // VP.9
  static const ControlMappingList kNone;  // lint-static-ok: immutable empty list
  return p.controlMappings ? *p.controlMappings : kNone;
}

const ControlMapping* findControlMapping(const Project& p, const ParamRef& target) noexcept {
  const ControlMappingList& v = controlMappingsOf(p);
  const auto it = std::lower_bound(v.begin(), v.end(), target, [](const ControlMapping& m, const ParamRef& t) { return m.target < t; });
  return it != v.end() && it->target == target ? &*it : nullptr;
}

ControlMapping controlMappingFor(DeviceId device, std::string_view param, std::string port, uint8_t channel,
                                 ControlSourceKind source, uint8_t number) {
  ControlMapping m;
  m.port = std::move(port);
  m.channel = channel;
  m.source = source;
  m.number = source == ControlSourceKind::Cc || source == ControlSourceKind::NoteVelocity ? number : 0;
  m.target = ParamRef::device(device, param);
  m.param = std::string(param);
  return m;
}

ControlMapping controlMappingFor(const ParamRef& target, std::string_view param, std::string port, uint8_t channel,
                                 ControlSourceKind source, uint8_t number) {  // MM.1
  if (target.kind == ParamKind::DeviceParam) return controlMappingFor(DeviceId{target.owner}, param, std::move(port), channel, source, number);
  ControlMapping m = controlMappingFor(DeviceId{}, "", std::move(port), channel, source, number);
  m.target = target;
  m.param.clear();
  return m;
}

bool paramTargetExists(const Project& p, const ParamRef& r) noexcept {  // MM.1
  if (!isAutomatable(r)) return false;
  switch (r.kind) {
    case ParamKind::DeviceParam: return findDevice(p, DeviceId{r.owner}).device != nullptr;
    case ParamKind::WireAmount: return findWire(p, WireId{r.owner}) != nullptr;
    case ParamKind::GrooveHardness:
    case ParamKind::GrooveSwing:
    case ParamKind::GrooveMode: {
      return findGroove(p, GrooveId{r.owner}) != nullptr && r.target <= 1;  // AQ.4: with or without sections, as its lanes
    }
    default: break;
  }
  if (isTrackParam(r.kind)) {
    const Track* t = findTrackPtr(p, TrackId{r.owner});
    if (t == nullptr) return false;
    if (r.kind != ParamKind::TrackSend) return true;
    // AQ.4: a send at -inf is not stored (Mixer::sends) but it is a knob like the others: its lane and its mapping stay.
    const Track* to = findTrackPtr(p, TrackId{r.target});
    return detail::trackHasSends(t->kind) && to != nullptr && to->kind == TrackKind::Return && to->id != t->id;
  }
  if (isTuningParamKind(r.kind)) {
    const TuningSlot* s = findTuning(p, TuningId{r.owner});
    if (s == nullptr) return false;
    switch (r.kind) {
      case ParamKind::TuningReference: return true;
      case ParamKind::TuningEquave: return s->def.edo() != nullptr;
      default: return s->def.mos() != nullptr;  // generator, period, stretch
    }
  }
  return false;
}

std::string controlSourceLabel(const ControlMapping& m) {
  static constexpr const char* kNames[12] = {"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
  std::string s;
  switch (m.source) {
    case ControlSourceKind::Cc: s = "CC " + std::to_string(m.number); break;
    case ControlSourceKind::PitchBend: s = "Pitch Bend"; break;
    case ControlSourceKind::ChannelPressure: s = "Pressure"; break;
    case ControlSourceKind::NoteVelocity:  // Ableton naming: key 60 = C3
      s = "Note " + std::string(kNames[m.number % 12]) + std::to_string(m.number / 12 - 2) + " (" + std::to_string(m.number) + ")";
      break;
  }
  if (m.channel != 0) s += " · ch " + std::to_string(m.channel);
  return s;
}

const SampleList& samplesOf(const Project& p) noexcept {
  static const SampleList kNone;
  return p.samples ? *p.samples : kNone;
}

const SampleRef* findSample(const Project& p, SampleId id) noexcept {
  const SampleList& v = samplesOf(p);
  const auto it = std::lower_bound(v.begin(), v.end(), id, [](const SampleRef& a, SampleId b) { return a.id < b; });
  return it != v.end() && it->id == id ? &*it : nullptr;
}

bool sameWireEnds(const WireList& a, const WireList& b) noexcept {
  return &a == &b || WireList::equal(a, b, [](const Wire& x, const Wire& y) {
           return x.id == y.id && x.from == y.from && x.to == y.to && x.law == y.law && x.normal == y.normal && x.chain == y.chain &&
                  x.bus == y.bus && x.noteSource == y.noteSource && x.mixer == y.mixer && x.recordInput == y.recordInput &&
                  x.mixerOut == y.mixerOut && x.single == y.single && x.param == y.param && x.port == y.port;
         });
}

const WireList& wiresOf(const Project& p) noexcept {
  static const WireList kNone;
  return p.wires ? *p.wires : kNone;
}

const NoteOutput* findNoteOutput(std::string_view port) noexcept {
  for (const NoteOutput& o : kNoteOutputs)
    if (o.port == port) return &o;
  return nullptr;
}

const Wire* findWire(const Project& p, WireId id) noexcept {
  return wiresOf(p).find(id);
}

const Track* laneHome(const Project& p, const ParamRef& r) noexcept {
  switch (r.kind) {
    case ParamKind::DeviceParam: return findDevice(p, DeviceId{r.owner}).track;
    case ParamKind::WireAmount: {
      const Wire* w = findWire(p, WireId{r.owner});
      return w != nullptr ? findDevice(p, w->to).track : nullptr;
    }
    default: return nullptr;
  }
}

Snapshot makeDefaultProject(IdSource& ids, bool wireMaster) {
  auto p = std::make_shared<Project>();
  p->timeline = std::make_shared<const Timeline>();
  TuningSlot slot;
  slot.id = ids.tuning();
  slot.name = "Tuning A";  // TU.2b: "tunings you define, A, B, C, D" (Q?-TU.3-a); New Tuning names the next letter
  slot.colour = Colour{0x5E9BD6};
  p->defaultTuning = slot.id;
  p->tunings = std::make_shared<const TuningList>(TuningList{std::make_shared<const TuningSlot>(std::move(slot))});
  p->locators = std::make_shared<const LocatorList>();
  p->master = std::make_shared<const Track>(makeTrack(ids.track(), TrackKind::Master, "Master"));
  // TX.all-free: the master's input → its mixer (its main path; main_path.h).
  if (wireMaster) {
    Wire w;
    w.id = ids.wire();
    w.noteSource = p->master->id;
    w.mixer = p->master->id;
    p->wires = std::make_shared<const WireList>(WireVec{std::move(w)});
  }
  // GL.5: the Master groove, disabled (straight) until switched on; its fixed id (ids.h kMasterGrooveId).
  p->masterGroove = kMasterGrooveId;
  p->grooves = std::make_shared<const GrooveList>(GrooveList{std::make_shared<const GrooveSlot>(defaultMasterGroove())});
  return p;
}

uint32_t maxEntityId(const Project& p) {
  uint32_t m = 0;
  auto see = [&m](uint32_t v) { m = std::max(m, v); };
  for (const TuningSlotPtr& s : *p.tunings) see(s->id.value);
  if (p.grooves)
    for (const GrooveSlotPtr& g : *p.grooves)
      if (g->id != kMasterGrooveId) see(g->id.value);  // (outside the counter: ids.h)
  for (const Locator& l : *p.locators) see(l.id.value);
  for (const Wire& w : wiresOf(p)) see(w.id.value);
  for (const SampleRef& r : samplesOf(p)) see(r.id.value);
  forEachTrack(p, [&](const Track& t, const Track*) {
    see(t.id.value);
    forEachDeviceIn(t.devices, [&](const Device& d) {
      see(d.id.value);
    });
    for (const LanePtr& l : t.lanes) {
      see(l->id.value);
      for (const Breakpoint& b : l->points) see(b.id.value);
    }
    auto seeClips = [&](const std::vector<ClipSlot>& clips) {
      for (const ClipSlot& c : clips) {
        see(c.id.value);
        if (c.clip) {
          for (const Note& n : c.clip->notes) see(n.id.value);
          for (const JiGroup& g : jiGroupsOf(*c.clip)) see(g.id.value);  // T7.13
        }
      }
    };
    seeClips(t.clips);
    for (const TakeLanePtr& l : t.takes) {  // T6.1
      see(l->id.value);
      seeClips(l->clips);
    }
  });
  return m;
}

std::optional<TrackPath> findTrack(const Project& p, TrackId id) noexcept {
  TrackPath path;
  if (p.master && p.master->id == id) {
    path.list = TrackList::Master;
    path.depth = 1;
    return path;
  }
  path.list = TrackList::Main;
  if (findIn(p.tracks, id, path, 0)) return path;
  path.list = TrackList::Returns;
  if (findIn(p.returns, id, path, 0)) return path;
  return std::nullopt;
}

const Track& trackAt(const Project& p, const TrackPath& path) noexcept {
  if (path.list == TrackList::Master) return *p.master;
  const Track* t = listOf(p, path.list)[path.index[0]].get();
  for (uint32_t l = 1; l < path.depth; ++l) t = t->children[path.index[l]].get();
  return *t;
}

const Track* findTrackPtr(const Project& p, TrackId id) noexcept {
  const auto path = findTrack(p, id);
  return path ? &trackAt(p, *path) : nullptr;
}

const Track* parentOf(const Project& p, const TrackPath& path) noexcept {
  if (path.list != TrackList::Main || path.depth <= 1) return nullptr;
  return &trackAt(p, path.parent());
}

const TuningSlot* findTuning(const Project& p, TuningId id) noexcept {
  for (const TuningSlotPtr& s : *p.tunings)
    if (s->id == id) return s.get();
  return nullptr;
}

const TuningSlot* defaultTuningOf(const Project& p) noexcept { return findTuning(p, p.defaultTuning); }

const GrooveSlot* findGroove(const Project& p, GrooveId id) noexcept {
  if (!p.grooves) return nullptr;
  for (const GrooveSlotPtr& g : *p.grooves)
    if (g->id == id) return g.get();
  return nullptr;
}

const GrooveSlot* masterGrooveOf(const Project& p) noexcept { return findGroove(p, p.masterGroove); }

const GrooveSlot* trackGroove(const Project& p, const TrackPath& path) noexcept {
  TrackPath at = path;
  while (at.depth > 0) {
    const GrooveAssignment& a = trackAt(p, at).groove;
    if (a.mode == GrooveMode::Off) return nullptr;
    if (a.mode == GrooveMode::Main) return findGroove(p, a.main);
    if (at.list != TrackList::Main || at.depth <= 1) break;  // a top-level track, a return, the master
    at = at.parent();
  }
  return masterGrooveOf(p);
}

const GrooveSlot* trackGroove(const Project& p, TrackId t) noexcept {
  const std::optional<TrackPath> path = findTrack(p, t);
  return path ? trackGroove(p, *path) : nullptr;
}

std::vector<TrackId> grooveUsers(const Project& p, GrooveId g) {
  std::vector<TrackId> out;
  // One walk carrying the inherited groove down the tree (no per-track path lookup).
  struct Walk {
    const Project& p;
    GrooveId g;
    std::vector<TrackId>& out;
    void operator()(const Track& t, GrooveId inherited, bool off) {
      if (t.groove.mode == GrooveMode::Off) off = true;
      else if (t.groove.mode == GrooveMode::Main) {
        inherited = t.groove.main;
        off = false;
      }
      if (!off && inherited == g) out.push_back(t.id);
      for (const TrackPtr& c : t.children) (*this)(*c, inherited, off);
    }
  } walk{p, g, out};
  for (const TrackPtr& t : p.tracks) walk(*t, p.masterGroove, false);
  for (const TrackPtr& t : p.returns) walk(*t, p.masterGroove, false);
  if (p.master) walk(*p.master, p.masterGroove, false);
  return out;
}

int32_t findClipIndex(const Track& t, ClipId id) noexcept {
  for (size_t i = 0; i < t.clips.size(); ++i)
    if (t.clips[i].id == id) return static_cast<int32_t>(i);
  return -1;
}

namespace {
bool findIn(const std::vector<DevicePtr>& list, DeviceId id, DeviceLoc& out) {
  for (size_t i = 0; i < list.size(); ++i)
    if (list[i]->id == id) {
      out.device = list[i].get();
      out.index = static_cast<uint32_t>(i);
      return true;
    }
  return false;
}
}  // namespace

namespace {
thread_local uint64_t searches = 0;  // deviceSearches()
}
uint64_t deviceSearches() noexcept { return searches; }

DeviceLoc findDevice(const Project& p, DeviceId id) noexcept {
  DeviceLoc out;
  if (!id.valid()) return out;
  ++searches;
  forEachTrack(p, [&](const Track& t, const Track*) {
    if (out.track) return;
    if (findIn(t.devices, id, out)) out.track = &t;
  });
  return out;
}

const TuningDef* effectiveTuning(const Project& p, const TrackPath& path, const NoteClip* clip) noexcept {
  if (clip && clip->tuning.mode != TuningMode::Inherit) return defOf(p, clip->tuning);
  TrackPath at = path;
  while (at.depth > 0) {
    const Track& t = trackAt(p, at);
    if (t.tuning.mode != TuningMode::Inherit) return defOf(p, t.tuning);
    if (at.list != TrackList::Main) break;
    at = at.parent();
  }
  const TuningSlot* d = defaultTuningOf(p);
  return d ? &d->def : nullptr;
}

}  // namespace pq::doc
