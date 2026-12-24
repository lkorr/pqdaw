// FD.2: the lane modules' N (pq/document/edit_ops.h "FD.2"; pq/document/modules.h "lane cables"). FD.3: the Spread's
// shape, seed and N (edit_ops.h "FD.3"). FD.4: the Matrix's N and stage count (edit_ops.h "FD.4").
#include <algorithm>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/meta.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/modules_reverb.h"
#include "pq/meta/registry.h"

namespace pq::doc::ops {

using namespace detail;

namespace {
constexpr std::string_view kStereoLaneCountText = "a cable of stereo lanes has 1 to 8 lanes (16 channels)";
// SL.1: kLaneStereoSetting of `module` set (1) or removed (mono lanes: no setting).
SetDeviceSetting stereoSetting(DeviceId module, bool stereo) {
  return SetDeviceSetting{module, std::string(kLaneStereoSetting), stereo ? std::optional<double>(1.0) : std::nullopt};
}
}  // namespace

EditResult setSpread(const Project& p, IdSource& ids, DeviceId module, const SpreadChange& change) {
  const std::optional<SpreadInfo> info = spreadInfo(p, module);
  if (!info) return invalid("not a Spread module");
  const uint32_t lanes = change.lanes.value_or(info->lanes), seed = change.seed.value_or(info->seed);
  const SpreadShape shape = change.shape.value_or(info->shape);
  const bool stereo = change.stereo.value_or(info->stereo);  // SL.1
  if (!laneCountValid(lanes)) return invalid("a lane cable has 1 to 16 lanes");
  if (!laneShapeValid(lanes, stereo)) return invalid(std::string(kStereoLaneCountText));
  if (seed > kSpreadMaxSeed) return invalid("a Spread's seed is 0 … " + std::to_string(kSpreadMaxSeed));
  if (static_cast<uint8_t>(shape) > static_cast<uint8_t>(SpreadShape::Scatter)) return invalid("no such Spread shape");
  const Track* track = findDevice(p, module).track;
  Edit out = makeEdit("Spread");
  Steps k(p);
  PQ_DOC_TRY(k.removeAll(info->roles.inner));
  const BlockSet set = spreadInside(ids, module, info->roles.min, info->roles.max, shape, lanes, seed, nullptr, stereo);
  PQ_DOC_TRY(k.addBlocks(track->id, set));
  for (const DevicePtr& d : set.devices) out.devices.push_back(d->id);
  if (lanes != info->lanes) PQ_DOC_TRY(k.add(SetDeviceSetting{module, std::string(kLaneCountSetting), static_cast<double>(lanes)}));
  if (stereo != info->stereo) PQ_DOC_TRY(k.add(stereoSetting(module, stereo)));
  if (shape != info->shape) PQ_DOC_TRY(k.add(SetDeviceSetting{module, std::string(kSpreadShapeSetting), static_cast<double>(shape)}));
  if (seed != info->seed) PQ_DOC_TRY(k.add(SetDeviceSetting{module, std::string(kSpreadSeedSetting), static_cast<double>(seed)}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

namespace {

// A wire like `w` with a fresh id and another start / end.
Wire rewired(IdSource& ids, Wire w, DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
  w.id = ids.wire();
  w.from = from;
  w.port = std::string(port);
  w.to = to;
  w.param = std::string(param);
  return w;
}

Status addBlocks(Steps& k, Edit& out, TrackId track, const BlockSet& set) {
  PQ_DOC_TRY(k.addBlocks(track, set));
  for (const DevicePtr& d : set.devices) out.devices.push_back(d->id);
  return ok();
}

// The ids of `devices` but `keep`'s.
std::vector<DeviceId> idsOf(const std::vector<const Device*>& devices, std::initializer_list<DeviceId> keep = {}) {
  std::vector<DeviceId> out;
  for (const Device* d : devices)
    if (std::find(keep.begin(), keep.end(), d->id) == keep.end()) out.push_back(d->id);
  return out;
}

// Several block sets as one (FD.8: placed in one pass: Steps::addBlocks).
void append(BlockSet& to, BlockSet from) {
  to.devices.insert(to.devices.end(), std::make_move_iterator(from.devices.begin()), std::make_move_iterator(from.devices.end()));
  to.wires.insert(to.wires.end(), std::make_move_iterator(from.wires.begin()), std::make_move_iterator(from.wires.end()));
}

// FD.4: the Matrix `info` given `lanes` lanes and `stages` stages (edit_ops.h "FD.4"). SL.1: and the kind `stereo`.
EditResult setMatrixShape(const Project& p, IdSource& ids, const MatrixInfo& info, uint32_t lanes, uint32_t stages, const char* label,
                          bool stereo) {
  const DeviceId matrix = info.roles.group;
  const DeviceLoc loc = findDevice(p, matrix);
  const TrackId track = loc.track->id;
  const std::vector<DevicePtr>& list = loc.track->devices;
  Edit out = makeEdit(label);
  Steps k(p);
  const MatrixRoles& r = info.roles;
  const bool reshaped = lanes != info.lanes || stereo != info.stereo;
  if (!info.complete || (!reshaped && stages == info.stages)) {
    // The whole inside again (a chain that is no longer all there, or the same shape asked again: a hand-edited inside
    // restored): everything inside goes but the Mix and Smear blocks (their values, automation and cables stay).
    bool guardOn = true;
    if (const Device* g = r.guard.valid() ? findDevice(p, r.guard).device : nullptr)
      if (const DeviceValue* v = g->param(kValueParam)) guardOn = v->value >= 0.5;
    PQ_DOC_TRY(k.removeAll(idsOf(groupMembers(list, matrix), {r.mix, r.smear})));
    MatrixOptions o;
    o.id = matrix;
    o.lanes = lanes;
    o.stereo = stereo;
    o.stages = stages;
    o.guard = guardOn;
    MatrixRoles made;
    BlockSet set = matrixBlocks(ids, o, &made);
    // Of the fresh set: not its group device, and not its Mix / Smear where the Matrix still has its own.
    const DeviceId mix = r.mix.valid() ? r.mix : made.mix, smear = r.smear.valid() ? r.smear : made.smear;
    BlockSet place;
    for (DevicePtr& d : set.devices) {
      if (d->id == matrix || (d->id == made.mix && r.mix.valid()) || (d->id == made.smear && r.smear.valid())) continue;
      place.devices.push_back(std::move(d));
    }
    for (Wire& w : set.wires) {
      if (w.from == made.mix) w.from = mix;
      if (w.from == made.smear) w.from = smear;
      place.wires.push_back(std::move(w));
    }
    PQ_DOC_TRY(addBlocks(k, out, track, place));
    made.mix = mix, made.smear = smear;
    PQ_DOC_TRY(k.add(SetDeviceSetting{matrix, std::string(kLaneCountSetting), static_cast<double>(lanes)}));
    if (stereo != info.stereo) PQ_DOC_TRY(k.add(stereoSetting(matrix, stereo)));
    PQ_DOC_TRY(k.add(SetDeviceSetting{matrix, std::string(kMatrixStagesSetting), static_cast<double>(stages)}));
    PQ_DOC_TRY(k.add(SetGroupPanel{matrix, std::make_shared<const Panel>(matrixPanel(made))}));
    batchOf(out).commands = std::move(k.commands);
    return out;
  }
  // N: the inside of every Mix and Delays stage again (their groups, and so the cables between the stages, stay).
  if (reshaped) {
    // (FD.8: every stage's old inside out, then every new inside in — two passes over the track, not two per stage)
    std::vector<DeviceId> old;
    BlockSet fresh;
    for (uint32_t s = 0; s < info.stages; ++s) {
      for (const Device* d : groupMembers(list, r.mixStage[s])) old.push_back(d->id);
      if (s < stages) append(fresh, matrixMixInside(ids, r.mixStage[s], lanes, r.mix, stereo));
    }
    for (uint32_t s = 0; s + 1 < info.stages; ++s) {
      for (const Device* d : groupMembers(list, r.delayStage[s])) old.push_back(d->id);
      if (s + 1 < stages) append(fresh, matrixDelayInside(ids, r.delayStage[s], lanes, s + 1, r.smear, stereo));
    }
    PQ_DOC_TRY(k.removeAll(old));
    PQ_DOC_TRY(addBlocks(k, out, track, fresh));
    if (lanes != info.lanes) PQ_DOC_TRY(k.add(SetDeviceSetting{matrix, std::string(kLaneCountSetting), static_cast<double>(lanes)}));
    if (stereo != info.stereo) PQ_DOC_TRY(k.add(stereoSetting(matrix, stereo)));
  }
  if (stages > info.stages) {
    // New stages after the last Mix: every cable out of its main output now starts at the new last Mix.
    const DeviceId last = r.mixStage.back();
    std::vector<Wire> onward;
    for (const Wire& w : wiresOf(p))
      if (w.from == last && w.port == kMainPort && !w.fromNoteSource() && !w.fromMixerOut()) onward.push_back(w);
    for (const Wire& w : onward) PQ_DOC_TRY(k.add(RemoveWire{w.id}));
    DeviceId at = last;
    BlockSet fresh;
    for (uint32_t s = info.stages + 1; s <= stages; ++s) {
      const DeviceId d = ids.device(), m = ids.device();
      fresh.devices.push_back(matrixStageGroup(d, matrix, MatrixRole::DelayStage, s - 1));
      fresh.devices.push_back(matrixStageGroup(m, matrix, MatrixRole::MixStage, s));
      append(fresh, matrixDelayInside(ids, d, lanes, s - 1, r.smear, stereo));
      append(fresh, matrixMixInside(ids, m, lanes, r.mix, stereo));
      fresh.wires.push_back(rewired(ids, Wire{}, at, kMainPort, d, kMainPort));
      fresh.wires.push_back(rewired(ids, Wire{}, d, kMainPort, m, kMainPort));
      at = m;
    }
    for (const Wire& w : onward) fresh.wires.push_back(rewired(ids, w, at, kMainPort, w.to, w.param));
    PQ_DOC_TRY(addBlocks(k, out, track, fresh));  // (FD.8: the new stages in one pass)
  } else if (stages < info.stages) {
    // The stages past the new last Mix go (Delays `stages` … and Mix `stages + 1` …); what the removed last Mix fed is
    // fed by what reached the first removed Delays.
    const DeviceId firstGone = r.delayStage[stages - 1], lastGone = r.mixStage.back();
    std::vector<Wire> into, onward;
    for (const Wire& w : wiresOf(p)) {
      if (w.to == firstGone && w.param == kMainPort && !w.toMixer()) into.push_back(w);
      if (w.from == lastGone && w.port == kMainPort && !w.fromNoteSource() && !w.fromMixerOut()) onward.push_back(w);
    }
    for (uint32_t s = stages; s < info.stages; ++s) {
      PQ_DOC_TRY(k.add(RemoveDevice{r.delayStage[s - 1]}));
      PQ_DOC_TRY(k.add(RemoveDevice{r.mixStage[s]}));
    }
    auto gone = [&](DeviceId d) { return d.valid() && findDevice(k.doc(), d).device == nullptr; };
    for (const Wire& a : into) {
      if (gone(a.from)) continue;
      for (const Wire& b : onward) {
        if (gone(b.to)) continue;
        Wire w = b;
        w.id = ids.wire();
        w.from = a.from;
        w.port = a.port;
        w.noteSource = a.noteSource;
        PQ_DOC_TRY(k.add(AddWire{w}));
      }
    }
  }
  if (stages != info.stages) PQ_DOC_TRY(k.add(SetDeviceSetting{matrix, std::string(kMatrixStagesSetting), static_cast<double>(stages)}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace

EditResult setMatrixStages(const Project& p, IdSource& ids, DeviceId matrix, uint32_t stages) {
  const std::optional<MatrixInfo> info = matrixInfo(p, matrix);
  if (!info) return invalid("not a Matrix module");
  if (stages < 1 || stages > kMaxMatrixStages) return invalid("a Matrix has 1 … 4 stages");
  return setMatrixShape(p, ids, *info, laneShapeValid(info->lanes, info->stereo) ? info->lanes : kDefaultLaneCount, stages, "Matrix Stages",
                        info->stereo);
}

EditResult setLaneMask(const Project& p, DeviceId module, uint32_t off) {
  const Device* d = findDevice(p, module).device;
  if (d == nullptr) return notFound("device not found");
  if (!isGroupDevice(*d) && !isAtomDevice(*d)) return invalid("a lane mask is a group's or an atom block's");
  Edit out = makeEdit("Lane Mask");
  Steps k(p);
  // (no setting = every lane: a module whose mask was reset is the module that never had one)
  if (off != laneMaskOff(*d))
    PQ_DOC_TRY(k.add(SetDeviceSetting{module, std::string(kLaneMaskSetting), off != 0 ? std::optional<double>(static_cast<double>(off)) : std::nullopt}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

// ---- SL.5: lane data of a native engine (edit_ops.h "SL.5"; lanes.h "Lane data") --------------------------------------

namespace {

struct EngineLanes {
  const Device* device = nullptr;
  const meta::Type* type = nullptr;
  const MetaInstance* inst = nullptr;  // its "" state (null: none stored — the type's default, no lanes)
};
Result<EngineLanes> engineLanes(const Project& p, DeviceId engine) {
  const Device* d = findDevice(p, engine).device;
  if (d == nullptr) return notFound("device not found");
  if (!isMetaDevice(*d)) return invalid("only a native engine has lane data");
  EngineLanes e;
  e.device = d;
  e.type = meta::findType(metaDeviceType(*d));
  if (e.type == nullptr) return invalid("unknown meta module type");
  e.inst = d->metaAt("");
  return e;
}
std::vector<DeviceValue> laneValuesOf(const EngineLanes& e) { return e.inst != nullptr ? e.inst->laneValues : std::vector<DeviceValue>{}; }
std::vector<MetaLaneData> laneDataOf(const EngineLanes& e) { return e.inst != nullptr ? e.inst->laneData : std::vector<MetaLaneData>{}; }
// `values` (sorted, unique) with `name` set to `v` (nullopt: removed); false: nothing changed.
bool setValueIn(std::vector<DeviceValue>& values, std::string_view name, std::optional<double> v) {
  const auto it = std::lower_bound(values.begin(), values.end(), name, [](const DeviceValue& x, std::string_view n) { return x.name < n; });
  const bool here = it != values.end() && it->name == name;
  if (!v) {
    if (!here) return false;
    values.erase(it);
    return true;
  }
  if (here) {
    if (it->value == *v) return false;
    it->value = *v;
    return true;
  }
  values.insert(it, DeviceValue{std::string(name), *v});
  return true;
}
// `values` without the spread params of `field` (every field's with `field` empty); false: none there.
bool dropSpreads(std::vector<DeviceValue>& values, std::string_view field) {
  return std::erase_if(values, [&](const DeviceValue& v) {
           std::string_view base;
           LaneSpreadPart part{};
           return parseLaneSpreadParam(v.name, base, part) && (field.empty() || base == field);
         }) != 0;
}
// The step that gives `e` this lane state (its "" state added first when the engine has none stored).
Status putLanes(Steps& k, const EngineLanes& e, std::vector<DeviceValue> values, std::vector<MetaLaneData> data) {
  if (e.inst == nullptr) {
    if (values.empty() && data.empty()) return ok();
    PQ_DOC_TRY(k.add(AddMetaInstance{e.device->id, "", defaultMetaInstance(*e.type)}));
  } else if (e.inst->laneValues == values && e.inst->laneData == data) {
    return ok();
  }
  return k.add(SetMetaLanes{e.device->id, "", std::move(values), std::move(data)});
}
// The lane count N of the cable engine `d`'s module is on (lanes.h laneTabsWidth; 0: none).
uint32_t engineLaneCount(const Project& p, const LaneWidths& widths, const Device& d) {
  const DeviceLoc l = findDevice(p, d.id);
  return l.device != nullptr ? laneTabsWidth(widths, l.list(), *l.device) : 0u;
}
Status laneInRange(const Project& p, const Device& d, uint32_t lane, uint32_t* lanes = nullptr) {
  if (lane >= kMaxLaneTabs) return invalid("a lane cable has at most " + std::to_string(kMaxLaneTabs) + " lanes");
  const uint32_t n = engineLaneCount(p, laneWidths(p), d);
  if (lanes != nullptr) *lanes = n;
  if (lane >= n)
    return invalid(n == 0 ? std::string("this module is on no lane cable")
                          : "lane " + std::to_string(lane + 1) + " is past the cable's " + std::to_string(n) + " lanes");
  return ok();
}
const meta::DataFieldSpec* knobOf(const meta::Type& t, std::string_view field) {
  const int32_t i = t.dataFieldIndex(field);
  return i >= 0 ? &t.dataFields[static_cast<size_t>(i)] : nullptr;
}
// All's knob position of data knob `f` of `e`.
double allPosition(const EngineLanes& e, const meta::DataFieldSpec& f) {
  const meta::DataPtr all = metaLaneData(*e.type, e.inst, 0, 0);
  const meta::DataValue* x = all != nullptr && all->kind == meta::DataValue::Kind::Record ? all->field(f.name) : nullptr;
  const double v = x != nullptr && x->kind == meta::DataValue::Kind::Number ? x->number : f.def;
  return std::clamp(dsp::curvePosition(meta::dataFieldCurve(f), v, 0.0), 0.0, 1.0);
}
// `data` without the type's data knobs (an own record's knobs are All's).
meta::DataPtr withoutKnobs(const meta::Type& t, meta::DataPtr data) {
  if (data == nullptr || data->kind != meta::DataValue::Kind::Record) return data;
  meta::DataValue rec = *data;
  std::erase_if(rec.fields, [&](const auto& f) { return t.dataFieldIndex(f.first) >= 0; });
  if (rec.fields.size() == data->fields.size()) return data;
  return std::make_shared<const meta::DataValue>(std::move(rec));
}
}  // namespace

EditResult setMetaLaneData(const Project& p, DeviceId engine, uint32_t lane, meta::DataPtr data) {
  Result<EngineLanes> e = engineLanes(p, engine);
  if (!e) return std::move(e).error();
  if (data != nullptr) PQ_DOC_TRY(laneInRange(p, *e->device, lane));
  else if (lane >= kMaxLaneTabs) return invalid("a lane cable has at most " + std::to_string(kMaxLaneTabs) + " lanes");
  std::vector<MetaLaneData> lanes = laneDataOf(*e);
  const auto it = std::lower_bound(lanes.begin(), lanes.end(), lane, [](const MetaLaneData& x, uint32_t l) { return x.lane < l; });
  const bool here = it != lanes.end() && it->lane == lane;
  const bool reset = data == nullptr;
  if (reset) {
    if (here) lanes.erase(it);
  } else {
    data = withoutKnobs(*e->type, std::move(data));
    if (here) it->data = std::move(data);
    else lanes.insert(it, MetaLaneData{lane, std::move(data)});
  }
  Edit out = makeEdit(reset ? "Reset Lane Data" : "Lane Data");
  out.devices.push_back(engine);
  Steps k(p);
  PQ_DOC_TRY(putLanes(k, *e, laneValuesOf(*e), std::move(lanes)));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult setMetaLaneField(const Project& p, DeviceId engine, const std::string& field, uint32_t lane, std::optional<double> position) {
  Result<EngineLanes> e = engineLanes(p, engine);
  if (!e) return std::move(e).error();
  const meta::DataFieldSpec* f = knobOf(*e->type, field);
  if (f == nullptr) return invalid("'" + field + "' is not a data knob of " + std::string(e->type->id));
  std::vector<DeviceValue> values = laneValuesOf(*e);
  std::optional<double> offset;
  if (position) {
    uint32_t n = 0;
    PQ_DOC_TRY(laneInRange(p, *e->device, lane, &n));
    const double spread = laneSpread(values, field).at(lane, n);
    offset = std::clamp(std::clamp(*position, 0.0, 1.0) - allPosition(*e, *f) - spread, -1.0, 1.0);
  } else if (lane >= kMaxLaneTabs) {
    return invalid("a lane cable has at most " + std::to_string(kMaxLaneTabs) + " lanes");
  }
  Edit out = makeEdit(position ? "Lane Value" : "Reset Lane Value");
  out.devices.push_back(engine);
  Steps k(p);
  if (setValueIn(values, laneParamName(field, lane), offset)) PQ_DOC_TRY(putLanes(k, *e, std::move(values), laneDataOf(*e)));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult setMetaFieldSpread(const Project& p, DeviceId engine, const std::string& field, const LaneSpreadChange& change) {
  Result<EngineLanes> e = engineLanes(p, engine);
  if (!e) return std::move(e).error();
  if (knobOf(*e->type, field) == nullptr) return invalid("'" + field + "' is not a data knob of " + std::string(e->type->id));
  if (change.shape && static_cast<uint8_t>(*change.shape) > static_cast<uint8_t>(SpreadShape::Scatter)) return invalid("no such Spread shape");
  if (change.seed && *change.seed > kSpreadMaxSeed) return invalid("a spread's seed is 0 ... " + std::to_string(kSpreadMaxSeed));
  std::vector<DeviceValue> values = laneValuesOf(*e);
  const LaneSpread now = laneSpread(values, field);
  // (lo > hi is kept: the lanes in reversed order — SL.4)
  const double lo = std::clamp(change.lo.value_or(now.lo), -1.0, 1.0), hi = std::clamp(change.hi.value_or(now.hi), -1.0, 1.0);
  if (now.on || change.lo || change.hi) {
    setValueIn(values, laneSpreadParamName(field, LaneSpreadPart::Lo), lo);
    setValueIn(values, laneSpreadParamName(field, LaneSpreadPart::Hi), hi);
  }
  const SpreadShape shape = change.shape.value_or(now.shape);
  const uint32_t seed = change.seed.value_or(now.seed);
  setValueIn(values, laneSpreadParamName(field, LaneSpreadPart::Shape),
             shape != SpreadShape::Even ? std::optional<double>(static_cast<double>(shape)) : std::nullopt);
  setValueIn(values, laneSpreadParamName(field, LaneSpreadPart::Seed),
             shape == SpreadShape::Random && seed != kLaneSpreadSeed ? std::optional<double>(static_cast<double>(seed)) : std::nullopt);
  Edit out = makeEdit("Spread");
  out.devices.push_back(engine);
  Steps k(p);
  PQ_DOC_TRY(putLanes(k, *e, std::move(values), laneDataOf(*e)));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult clearMetaFieldSpread(const Project& p, DeviceId engine, const std::string& field) {
  Result<EngineLanes> e = engineLanes(p, engine);
  if (!e) return std::move(e).error();
  Edit out = makeEdit("Clear Spread");
  out.devices.push_back(engine);
  Steps k(p);
  std::vector<DeviceValue> values = laneValuesOf(*e);
  if (dropSpreads(values, field)) PQ_DOC_TRY(putLanes(k, *e, std::move(values), laneDataOf(*e)));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

// ---- FD.10: lane tabs (edit_ops.h "FD.10"; lanes.h "Lane tabs") ------------------------------------------------------

EditResult setLaneParam(const Project& p, DeviceId block, uint32_t lane, std::optional<double> position) {
  const Device* d = findDevice(p, block).device;
  if (d == nullptr) return notFound("device not found");
  if (!isValueDevice(*d)) return invalid("only a value block's control has lane overrides");
  if (lane >= kMaxLaneTabs) return invalid("a lane cable has at most " + std::to_string(kMaxLaneTabs) + " lanes");
  // SW-A-05: a lane its module's cable has (a value set past N goes to a lane nothing plays); a reset always goes.
  std::optional<LaneWidths> widths;
  if (position) {
    const DeviceLoc l = findDevice(p, block);
    widths.emplace(laneWidths(p));
    if (const uint16_t n = laneTabsWidth(*widths, l.list(), *l.device); lane >= n)
      return invalid(n == 0 ? std::string("this control is on no lane cable")
                            : "lane " + std::to_string(lane + 1) + " is past the cable's " + std::to_string(n) + " lanes");
  }
  if (position && lowersAsLiteral(p, *d))
    return invalid("'" + (d->name.empty() ? std::string("this control") : d->name) +
                   "' chooses what the module does: it is the same on every lane");
  // FD.11 / FD.12: the lane's offset from All and its spread (lanes.h "Lane tabs": lane = clamp01(All + spread + offset)).
  std::optional<double> offset;
  if (position) {
    const DeviceValue* all = d->param(kValueParam);
    double spread = 0.0;
    if (const LaneSpread sp = laneSpread(*d); sp.on) {  // (its lane's share needs the cable's N: one estimate, only then)
      const DeviceLoc l = findDevice(p, block);
      spread = sp.at(lane, laneTabsWidth(*widths, l.list(), *l.device));
    }
    offset = std::clamp(std::clamp(*position, 0.0, 1.0) - (all != nullptr ? all->value : 0.0) - spread, -1.0, 1.0);
  }
  Edit out = makeEdit(position ? "Lane Value" : "Reset Lane Value");
  out.devices.push_back(block);
  Steps k(p);
  const std::string name = laneParamName(kValueParam, lane);
  const DeviceValue* now = d->param(name);
  if ((now == nullptr) != !offset || (now != nullptr && offset && now->value != *offset))
    PQ_DOC_TRY(k.add(SetDeviceParam{block, name, offset}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

namespace {
// Removes the offsets of `module`'s controls for which `drop(lane)` holds; `copyFrom` (optional): sets each control
// with an offset or a spread to All := that lane's position first and removes its spread too (copyLaneToAll).
EditResult dropLanes(const Project& p, DeviceId module, const char* label, const std::function<bool(uint32_t)>& drop,
                     std::optional<uint32_t> copyFrom) {
  if (findDevice(p, module).device == nullptr) return notFound("device not found");
  Edit out = makeEdit(label);
  Steps k(p);
  std::optional<LaneWidths> widths;  // (copyLaneToAll of a spread: its lane's share needs the cable's N)
  for (const Device* d : laneTabBlocks(p, module)) {
    const uint32_t mask = laneOffsetMask(*d);
    const bool spread = copyFrom && laneSpread(*d).on;
    if (mask == 0 && !spread) continue;
    if (copyFrom && ((mask >> *copyFrom & 1u) != 0 || spread)) {  // FD.11: All := the lane's position (clamped)
      const DeviceValue* all = d->param(kValueParam);
      const double a = all != nullptr ? all->value : 0.0;  // (none stored: the Value patch's default, 0)
      uint32_t lanes = 0;
      if (spread) {
        if (!widths) widths = laneWidths(p);
        lanes = laneTabsWidth(*widths, findDevice(p, d->id).list(), *d);
      }
      const double v = lanePosition(*d, *copyFrom, a, lanes);
      if (all == nullptr || all->value != v) PQ_DOC_TRY(k.add(SetDeviceParam{d->id, std::string(kValueParam), v}));
    }
    std::vector<std::string> names;
    for (const DeviceValue& v : d->params) {
      std::string_view base;
      uint32_t lane = 0;
      LaneSpreadPart part{};
      if (parseLaneParam(v.name, base, lane) && drop(lane)) names.push_back(v.name);
      else if (spread && parseLaneSpreadParam(v.name, base, part)) names.push_back(v.name);  // FD.12: copy: the spread goes
    }
    for (std::string& n : names) PQ_DOC_TRY(k.add(SetDeviceParam{d->id, std::move(n), std::nullopt}));
    out.devices.push_back(d->id);
  }
  // SL.5 (lanes.h "Lane data"): the module's native engines' lane data — data knobs' offsets and spreads, own records.
  for (const Device* d : laneDataEngines(p, module)) {
    Result<EngineLanes> e = engineLanes(k.doc(), d->id);
    if (!e || e->inst == nullptr) continue;
    const bool spread = copyFrom && metaHasSpread(*e->inst);
    if (copyFrom && ((metaLaneMask(*e->inst) >> *copyFrom & 1u) != 0 || spread)) {  // All := the lane's record
      if (!widths) widths = laneWidths(p);
      const uint32_t n = std::max(engineLaneCount(p, *widths, *d), *copyFrom + 1);
      meta::DataPtr now = metaLaneData(*e->type, e->inst, *copyFrom, n);
      if (!meta::dataEqual(now, e->inst->data)) PQ_DOC_TRY(k.add(SetMetaData{d->id, "", std::move(now)}));
      e = engineLanes(k.doc(), d->id);
      if (!e || e->inst == nullptr) continue;
    }
    std::vector<DeviceValue> values = laneValuesOf(*e);
    std::erase_if(values, [&](const DeviceValue& v) {
      std::string_view base;
      uint32_t lane = 0;
      return parseLaneParam(v.name, base, lane) && drop(lane);
    });
    if (spread) dropSpreads(values, {});
    std::vector<MetaLaneData> data = laneDataOf(*e);
    std::erase_if(data, [&](const MetaLaneData& x) { return drop(x.lane); });
    PQ_DOC_TRY(putLanes(k, *e, std::move(values), std::move(data)));
    out.devices.push_back(d->id);
  }
  batchOf(out).commands = std::move(k.commands);
  return out;
}
}  // namespace

EditResult resetLane(const Project& p, DeviceId module, uint32_t lane) {
  return dropLanes(p, module, "Reset Lane", [lane](uint32_t l) { return l == lane; }, std::nullopt);
}
EditResult copyLaneToAll(const Project& p, DeviceId module, uint32_t lane) {
  if (lane >= kMaxLaneTabs) return invalid("a lane cable has at most " + std::to_string(kMaxLaneTabs) + " lanes");
  return dropLanes(p, module, "Copy Lane to All", [](uint32_t) { return true; }, lane);
}
EditResult resetAllLanes(const Project& p, DeviceId module) {
  return dropLanes(p, module, "Reset All Lanes", [](uint32_t) { return true; }, std::nullopt);
}

// ---- FD.12: a control's live spread (edit_ops.h "FD.12"; lanes.h "Lane tabs") ---------------------------------------

EditResult setLaneSpread(const Project& p, DeviceId block, const LaneSpreadChange& change) {
  const Device* d = findDevice(p, block).device;
  if (d == nullptr) return notFound("device not found");
  if (!isValueDevice(*d)) return invalid("only a value block's control has a spread");
  if (lowersAsLiteral(p, *d))
    return invalid("'" + (d->name.empty() ? std::string("this control") : d->name) +
                   "' chooses what the module does: it is the same on every lane");
  if (change.shape && static_cast<uint8_t>(*change.shape) > static_cast<uint8_t>(SpreadShape::Scatter))
    return invalid("no such Spread shape");
  if (change.seed && *change.seed > kSpreadMaxSeed) return invalid("a spread's seed is 0 ... " + std::to_string(kSpreadMaxSeed));
  const LaneSpread now = laneSpread(*d);
  // (SL.4: lo > hi is kept: the lanes in reversed order.)
  const double lo = std::clamp(change.lo.value_or(now.lo), -1.0, 1.0), hi = std::clamp(change.hi.value_or(now.hi), -1.0, 1.0);
  Edit out = makeEdit("Spread");
  out.devices.push_back(block);
  Steps k(p);
  std::vector<SetDeviceParam> sets;
  auto set = [&](LaneSpreadPart part, std::optional<double> v) {
    std::string name = laneSpreadParamName(kValueParam, part);
    const DeviceValue* x = d->param(name);
    if ((x == nullptr) == !v.has_value() && (x == nullptr || x->value == *v)) return;
    sets.push_back(SetDeviceParam{block, std::move(name), v});
  };
  // The ends: both stored once the spread is on (or made by this change); its shape only when not Even, its seed only
  // for Random (the defaults otherwise: one document for one spread).
  if (now.on || change.lo || change.hi) {
    set(LaneSpreadPart::Lo, lo);
    set(LaneSpreadPart::Hi, hi);
  }
  const SpreadShape shape = change.shape.value_or(now.shape);
  const uint32_t seed = change.seed.value_or(now.seed);
  set(LaneSpreadPart::Shape, shape != SpreadShape::Even ? std::optional<double>(static_cast<double>(shape)) : std::nullopt);
  set(LaneSpreadPart::Seed, shape == SpreadShape::Random && seed != kLaneSpreadSeed ? std::optional<double>(static_cast<double>(seed))
                                                                                      : std::nullopt);
  for (SetDeviceParam& c : sets) PQ_DOC_TRY(k.add(std::move(c)));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult clearLaneSpread(const Project& p, DeviceId module, DeviceId block) {
  if (findDevice(p, block.valid() ? block : module).device == nullptr) return notFound("device not found");
  Edit out = makeEdit("Clear Spread");
  Steps k(p);
  std::vector<const Device*> blocks;
  if (block.valid()) blocks.push_back(findDevice(p, block).device);
  else blocks = laneTabBlocks(p, module);
  // SL.5: a native engine's data knobs (the module's engines, or `block` when it is one).
  std::vector<const Device*> engines;
  if (!block.valid()) engines = laneDataEngines(p, module);
  else if (isMetaDevice(*blocks.front())) engines = blocks;
  for (const Device* d : engines) {
    Result<EngineLanes> e = engineLanes(k.doc(), d->id);
    if (!e || e->inst == nullptr) continue;
    std::vector<DeviceValue> values = e->inst->laneValues;
    if (!dropSpreads(values, {})) continue;
    PQ_DOC_TRY(putLanes(k, *e, std::move(values), e->inst->laneData));
    out.devices.push_back(d->id);
  }
  for (const Device* d : blocks) {
    std::vector<std::string> names;
    for (const DeviceValue& v : d->params) {
      std::string_view base;
      LaneSpreadPart part{};
      if (parseLaneSpreadParam(v.name, base, part)) names.push_back(v.name);
    }
    if (names.empty()) continue;
    for (std::string& n : names) PQ_DOC_TRY(k.add(SetDeviceParam{d->id, std::move(n), std::nullopt}));
    out.devices.push_back(d->id);
  }
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult setReverb(const Project& p, IdSource& ids, DeviceId reverb, const ReverbChange& change) {
  const std::optional<ReverbInfo> info = reverbInfo(p, reverb);
  if (!info) return invalid("not a Reverb");
  const uint32_t lanes = change.lanes.value_or(laneCountValid(info->lanes) ? info->lanes : kDefaultLaneCount);
  const ReverbPreset preset = change.preset.value_or(info->preset);
  if (!laneCountValid(lanes)) return invalid("a lane cable has 1 to 16 lanes");
  if (static_cast<uint8_t>(preset) < 1 || static_cast<uint8_t>(preset) > 3) return invalid("no such Reverb preset");
  const DeviceLoc loc = findDevice(p, reverb);
  const TrackId track = loc.track->id;
  Edit out = makeEdit(change.preset ? "Reverb Preset" : "Lane Count");
  Steps k(p);
  ReverbRoles r = info->roles;
  ReverbOptions o;
  o.id = reverb;
  o.preset = preset;
  o.lanes = lanes;
  ReverbRoles made;
  BlockSet set = reverbBlocks(ids, o, &made);
  // The knobs that are still there stay (their values, automation and cables); everything else inside is replaced.
  struct Knob {
    ReverbRole role = ReverbRole::None;
    DeviceId kept, fresh;
    double value = 0.0;
  };
  const ReverbPresetValues& pv = reverbPreset(preset);
  auto valueOf = [&pv](ReverbRole role) {
    switch (role) {
      case ReverbRole::Size: return pv.size;
      case ReverbRole::Decay: return pv.decay;
      case ReverbRole::Damp: return pv.damp;
      case ReverbRole::Mod: return pv.mod;
      case ReverbRole::Predelay: return pv.predelay;
      case ReverbRole::Mix: return pv.mix;
      case ReverbRole::ModRate: return pv.modHz;
      case ReverbRole::ModSpread: return 1.0;
      case ReverbRole::DampFreq: return pv.dampHz;
      case ReverbRole::LowCut: return kReverbLowCutMin;
      case ReverbRole::HighCut: return kReverbHighCutMax;
      case ReverbRole::None: break;
    }
    return 0.0;
  };
  Knob knobs[kReverbRoleCount];
  for (uint32_t i = 0; i < kReverbRoleCount; ++i) {
    const auto role = static_cast<ReverbRole>(i + 1);
    knobs[i] = {role, r.knob(role), made.knob(role), valueOf(role)};
  }
  auto keptOf = [&](DeviceId fresh) {
    for (const Knob& x : knobs)
      if (x.fresh == fresh && x.kept.valid()) return x.kept;
    return DeviceId{};
  };
  auto isKept = [&](DeviceId d) {
    return std::any_of(std::begin(knobs), std::end(knobs), [&](const Knob& x) { return x.kept == d; });
  };
  std::vector<DeviceId> old;
  for (const Device* d : groupMembers(loc.track->devices, reverb))
    if (!isKept(d->id)) old.push_back(d->id);
  PQ_DOC_TRY(k.removeAll(old));
  BlockSet place;
  for (DevicePtr& d : set.devices) {
    if (d->id == reverb || keptOf(d->id).valid()) continue;
    place.devices.push_back(std::move(d));
  }
  for (Wire& w : set.wires) {
    if (const DeviceId kept = keptOf(w.from); kept.valid()) w.from = kept;
    place.wires.push_back(std::move(w));
  }
  PQ_DOC_TRY(addBlocks(k, out, track, place));
  // Another preset: its values on the kept knobs — but Mix, which is the user's send level, not the room.
  if (preset != info->preset)
    for (const Knob& x : knobs) {
      if (!x.kept.valid() || x.role == ReverbRole::Mix) continue;
      const dsp::Curve c = reverbCurve(x.role);
      PQ_DOC_TRY(k.add(SetDeviceParam{x.kept, std::string(kValueParam), std::clamp(dsp::curvePosition(c, dsp::curveOutput(c, x.value), 0.0), 0.0, 1.0)}));
    }
  for (const Knob& x : knobs)
    if (x.kept.valid()) made.knob(x.role) = x.kept;
  PQ_DOC_TRY(k.add(SetDeviceSetting{reverb, std::string(kLaneCountSetting), static_cast<double>(lanes)}));
  PQ_DOC_TRY(k.add(SetDeviceSetting{reverb, std::string(kReverbPresetSetting), static_cast<double>(preset)}));
  PQ_DOC_TRY(k.add(SetGroupPanel{reverb, std::make_shared<const Panel>(reverbPanel(made))}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

namespace {

// One module's N and kind (edit_ops.h "FD.2", "SL.1"): what setLaneCount / setLaneStereo do to each module of the cable.
EditResult setOneLaneShape(const Project& p, IdSource& ids, DeviceId module, uint32_t lanes, bool stereo, const char* label) {
  if (const std::optional<MatrixInfo> matrix = matrixInfo(p, module)) {  // FD.4
    if (!laneCountValid(lanes)) return invalid("a lane cable has 1 to 16 lanes");
    if (!laneShapeValid(lanes, stereo)) return invalid(std::string(kStereoLaneCountText));
    return setMatrixShape(p, ids, *matrix, lanes, matrix->stages, label, stereo);
  }
  if (spreadInfo(p, module)) {  // FD.3: the same N chip
    SpreadChange c;
    c.lanes = lanes;
    c.stereo = stereo;
    return setSpread(p, ids, module, c);
  }
  const std::optional<LaneModuleInfo> info = laneModuleInfo(p, module);
  if (!info) return invalid("not a lane module (Lanes, Merge, Unpack, Pack, Matrix)");
  if (!laneCountValid(lanes)) return invalid("a lane cable has 1 to 16 lanes");
  if (!laneShapeValid(lanes, stereo)) return invalid(std::string(kStereoLaneCountText));
  const Track* track = findDevice(p, module).track;
  Edit out = makeEdit(label);
  Steps k(p);
  // The lane blocks that stay keep their cables (Unpack's outputs, Pack's inputs); everything else inside is rebuilt.
  // SL.1: when the KIND changes every lane block is another block (a mono jack's `channel`, a stereo Unpack jack's
  // `pack`, a stereo Pack jack's group): none is kept, and the cables on the jacks of the lanes that stay are made
  // again on the new blocks (fresh wire ids; law, amount and polarity kept).
  const bool jacks = info->kind == LaneModule::Unpack || info->kind == LaneModule::Pack;
  const bool unpack = info->kind == LaneModule::Unpack;
  const bool rekind = stereo != info->stereo;
  const size_t staying = std::min<size_t>(info->roles.lane.size(), lanes);
  std::vector<DeviceId> keep;
  if (jacks && !rekind) keep.assign(info->roles.lane.begin(), info->roles.lane.begin() + staying);
  std::vector<std::pair<size_t, Wire>> moved;  // (lane, its jack's cable)
  if (jacks && rekind)
    for (size_t i = 0; i < staying; ++i)
      for (const Wire& w : wiresOf(p)) {
        const DeviceId block = info->roles.lane[i];
        if (unpack ? (w.from == block && !w.fromNoteSource() && !w.fromMixerOut() && w.port != kGroupInPort)
                   : (w.to == block && !w.toMixer() && w.param != kGroupOutPort))
          moved.emplace_back(i, w);
      }
  std::vector<DeviceId> old;
  for (const DeviceId d : info->roles.lane)
    if (std::find(keep.begin(), keep.end(), d) == keep.end()) old.push_back(d);
  old.insert(old.end(), info->roles.inner.begin(), info->roles.inner.end());
  PQ_DOC_TRY(k.removeAll(old));
  LaneModuleRoles roles;
  BlockSet set = laneModuleInside(ids, info->kind, module, lanes, keep, &roles, stereo);
  for (const auto& [lane, w] : moved) {
    const DeviceId block = roles.lane[lane];
    set.wires.push_back(unpack ? rewired(ids, w, block, "out", w.to, w.param)
                               : rewired(ids, w, w.from, w.port, block, stereo ? kMainPort : std::string_view("x")));
  }
  PQ_DOC_TRY(addBlocks(k, out, track->id, set));
  PQ_DOC_TRY(k.add(SetDeviceSetting{module, std::string(kLaneCountSetting), static_cast<double>(lanes)}));
  if (rekind) PQ_DOC_TRY(k.add(stereoSetting(module, stereo)));
  PQ_DOC_TRY(k.add(SetGroupPanel{module, std::make_shared<const Panel>(laneModulePanel(info->kind, module, lanes, roles.lane, stereo))}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

// BR25.A2: whether `d` is a module that takes a lane cable at its main input (a Merge, an Unpack, a Matrix) with the number and
// kind of lanes every one is made with (the document does not know whether an 8 was chosen by hand).
bool lanesNotSet(const Device& d) {
  if (!isGroupDevice(d) || laneStereoOf(d)) return false;
  const DeviceValue *count = d.setting(kLaneCountSetting), *is = d.setting(kLaneModuleSetting);
  if (count == nullptr || count->value != static_cast<double>(kDefaultLaneCount)) return false;
  const LaneModule kind = is != nullptr ? static_cast<LaneModule>(static_cast<uint8_t>(is->value)) : LaneModule::None;
  return kind == LaneModule::Merge || kind == LaneModule::Unpack || d.setting(kMatrixStagesSetting) != nullptr;
}

// BR25.A2: whether `after` (`before` with another shape for `modules`, their insides rebuilt) still has all that was made there:
// every cable but those inside one of the modules, the lane offsets, spreads and lane data of controls and engines, the automation.
bool keepsLanesInUse(const Project& before, const Project& after, const std::vector<DeviceId>& modules) {
  const auto moduleOf = [&](DeviceId x) {  // the one of `modules` that x is or is in
    for (const Device* d = findDevice(before, x).device; d != nullptr; d = d->group.valid() ? findDevice(before, d->group).device : nullptr)
      if (std::find(modules.begin(), modules.end(), d->id) != modules.end()) return d->id;
    return DeviceId{};
  };
  for (const Wire& w : wiresOf(before)) {
    if (findWire(after, w.id) != nullptr) continue;
    const DeviceId from = moduleOf(w.from), to = moduleOf(w.to);
    if (!from.valid() || from != to || (w.from == from && w.port != kGroupInPort) || (w.to == to && w.param != kGroupOutPort)) return false;
  }
  bool kept = true;
  size_t automated = 0, still = 0;
  forEachTrack(after, [&](const Track& t, const Track*) { still += t.lanes.size(); });
  forEachTrack(before, [&](const Track& t, const Track*) {
    automated += t.lanes.size();
    for (const DevicePtr& d : t.devices) {
      const MetaInstance* data = isMetaDevice(*d) ? d->metaAt("") : nullptr;
      const uint32_t offsets = isValueDevice(*d) ? laneOffsetMask(*d) : 0u;
      const bool spread = isValueDevice(*d) && laneSpread(*d).on;
      if (!kept || (offsets == 0 && !spread && (data == nullptr || !data->hasLanes()))) continue;
      const Device* now = findDevice(after, d->id).device;
      if (now == nullptr) {
        kept = false;
      } else if (data != nullptr) {
        const MetaInstance* left = now->metaAt("");
        kept = left != nullptr && left->laneValues.size() == data->laneValues.size() && left->laneData.size() == data->laneData.size();
      } else {
        kept = laneOffsetMask(*now) == offsets && laneSpread(*now).on == spread;
      }
    }
  });
  return kept && still == automated;
}

// FD.9 / SL.1: N and the kind are the CABLE's — every module with an N on the lane cable of `module` given (lanes,
// stereo) in one step: `module` itself always (the same shape again restores a hand-edited inside), the others when
// theirs differs; then the lane offsets of the lanes that are gone dropped. `cable`: those modules (laneCableModules;
// takeLaneShape: the ones that take the lanes).
EditResult setCableShape(const Project& p, IdSource& ids, DeviceId module, uint32_t lanes, bool stereo, const char* label,
                         const std::vector<DeviceId>& cable) {
  if (cable.empty()) return setOneLaneShape(p, ids, module, lanes, stereo, label);  // (not a lane module: its refusal)
  Edit out = makeEdit(label);
  Steps k(p);
  auto same = [&](DeviceId d) {
    const Device* dev = findDevice(k.doc(), d).device;
    const DeviceValue* v = dev != nullptr ? dev->setting(kLaneCountSetting) : nullptr;
    return v != nullptr && static_cast<uint32_t>(v->value) == lanes && laneStereoOf(*dev) == stereo;
  };
  for (const DeviceId d : cable) {
    if (d != module && same(d)) continue;
    EditResult one = setOneLaneShape(k.doc(), ids, d, lanes, stereo, label);
    if (!one) return one.error();
    PQ_DOC_TRY(k.add(one));
    out.devices.insert(out.devices.end(), one->devices.begin(), one->devices.end());
  }
  // FD.10 (lanes.h "Lane tabs"): the controls whose module's N changed keep the overrides of the lanes that stay; the
  // others go (new lanes follow All). Only when some control has overrides (two width estimates otherwise not made).
  std::vector<const Device*> laned;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const DevicePtr& d : t.devices)
      if (isValueDevice(*d) && laneOffsetMask(*d) != 0) laned.push_back(d.get());
  });
  if (!laned.empty()) {
    const LaneWidths before = laneWidths(p), after = laneWidths(k.doc());
    for (const Device* d : laned) {
      const DeviceLoc l0 = findDevice(p, d->id), l1 = findDevice(k.doc(), d->id);
      if (l1.device == nullptr) continue;
      const uint32_t n0 = laneTabsWidth(before, l0.list(), *l0.device), n1 = laneTabsWidth(after, l1.list(), *l1.device);
      if (n0 == 0 || n0 == n1) continue;
      std::vector<std::string> gone;  // (named first: each step replaces k.doc())
      for (const DeviceValue& v : l1.device->params) {
        std::string_view base;
        uint32_t lane = 0;
        if (parseLaneParam(v.name, base, lane) && lane >= lanes) gone.push_back(v.name);
      }
      for (std::string& n : gone) PQ_DOC_TRY(k.add(SetDeviceParam{d->id, std::move(n), std::nullopt}));
    }
  }
  // SL.5 (lanes.h "Lane data"): the same for native engines' lane data (offsets and own records of the lanes gone).
  std::vector<const Device*> engines;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const DevicePtr& d : t.devices)
      if (const MetaInstance* m = isMetaDevice(*d) ? d->metaAt("") : nullptr; m != nullptr && m->hasLanes()) engines.push_back(d.get());
  });
  if (!engines.empty()) {
    const LaneWidths before = laneWidths(p), after = laneWidths(k.doc());
    for (const Device* d : engines) {
      const uint32_t n0 = engineLaneCount(p, before, *d), n1 = engineLaneCount(k.doc(), after, *d);
      if (n0 == 0 || n0 == n1) continue;
      Result<EngineLanes> e = engineLanes(k.doc(), d->id);
      if (!e || e->inst == nullptr) continue;
      std::vector<DeviceValue> values = e->inst->laneValues;
      std::erase_if(values, [&](const DeviceValue& v) {
        std::string_view base;
        uint32_t lane = 0;
        return parseLaneParam(v.name, base, lane) && lane >= lanes;
      });
      std::vector<MetaLaneData> data = e->inst->laneData;
      std::erase_if(data, [&](const MetaLaneData& x) { return x.lane >= lanes; });
      PQ_DOC_TRY(putLanes(k, *e, std::move(values), std::move(data)));
    }
  }
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace

EditResult setLaneCount(const Project& p, IdSource& ids, DeviceId module, uint32_t lanes) {
  if (reverbInfo(p, module)) {  // FD.6: the same N chip (its lane cables are inside it: the Reverb rebuilds them)
    ReverbChange c;
    c.lanes = lanes;
    return setReverb(p, ids, module, c);
  }
  // SL.1: the kind stays what `module` has (and the whole cable takes it with the N).
  const Device* m = findDevice(p, module).device;
  return setCableShape(p, ids, module, lanes, m != nullptr && laneStereoOf(*m), "Lane Count", laneCableModules(p, module));
}

EditResult takeLaneShape(const Project& p, IdSource& ids, WireId cable) {
  const Wire* in = findWire(p, cable);
  const Device* target = in != nullptr && !in->toMixer() ? findDevice(p, in->to).device : nullptr;
  if (target == nullptr || !lanesNotSet(*target)) return invalid("not a module whose lanes were never set");
  for (const Wire& w : wiresOf(p))
    if (w.id != cable && !w.toMixer() && w.to == in->to && w.param != kGroupOutPort) return invalid("another cable goes into the module");
  const LaneWidths before = laneWidths(p);
  const LaneShape shape = before.shapeOf(cable);
  if (!laneShapeValid(shape.lanes, shape.stereo) || shape == LaneShape{kDefaultLaneCount, false}) return invalid("no other lanes to take");
  // Who takes them: `target` and every module like it on its cable. One with another N of its own stays, and so does the cable.
  std::vector<DeviceId> takers;
  for (const DeviceId id : laneCableModules(p, in->to)) {
    const Device& d = *findDevice(p, id).device;
    if (lanesNotSet(d)) takers.push_back(id);
    else if (const DeviceValue* n = d.setting(kLaneCountSetting); n == nullptr || n->value != static_cast<double>(shape.lanes))
      return invalid("another module on the cable has its own number of lanes");
  }
  EditResult set = setCableShape(p, ids, in->to, shape.lanes, shape.stereo, "Lane Count", takers);
  if (!set) return set;
  Steps k(p);
  PQ_DOC_TRY(k.add(set));
  if (!keepsLanesInUse(p, k.doc(), takers)) return invalid("lanes that would go are in use");
  // Nothing on the way may be refused for it: a kind that meets the other one, a module bound to another N, a control.
  const LaneWidths after = laneWidths(k.doc());
  const auto has = [](const std::vector<WireId>& list, WireId w) { return std::find(list.begin(), list.end(), w) != list.end(); };
  for (const WireId w : after.conflicts)
    if (!has(before.conflicts, w)) return invalid("mono and stereo lanes would meet");
  for (const WireId w : after.refused)
    if (!has(before.refused, w)) return invalid("a control would refuse its lanes");
  for (const auto& [id, n] : after.bound)
    if (before.boundOf(id) == 0 || std::find(takers.begin(), takers.end(), id) != takers.end()) return invalid("a module would refuse its lanes");
  return set;
}

EditResult setLaneStereo(const Project& p, IdSource& ids, DeviceId module, bool stereo) {
  const Device* m = findDevice(p, module).device;
  if (m == nullptr) return notFound("device not found");
  if (reverbInfo(p, module)) return invalid("The Reverb's lanes are inside it: open it and set them on its modules");
  const DeviceValue* count = m->setting(kLaneCountSetting);
  uint32_t lanes = count != nullptr && count->value >= 1.0 && count->value <= kMaxLaneCount ? static_cast<uint32_t>(count->value) : 0u;
  if (!laneCountValid(lanes)) lanes = kDefaultLaneCount;
  // N stays; 16 lanes become 8 stereo lanes (16 channels is the widest lane cable: QUESTIONS Q?-SL.1-b).
  if (stereo && lanes > kMaxStereoLaneCount) lanes = kMaxStereoLaneCount;
  return setCableShape(p, ids, module, lanes, stereo, stereo ? "Stereo Lanes" : "Mono Lanes", laneCableModules(p, module));
}

EditResult wrapInLanes(const Project& p, IdSource& ids, DeviceId module) {
  const Device* m = findDevice(p, module).device;
  const DeviceValue* count = m != nullptr ? m->setting(kLaneCountSetting) : nullptr;
  const uint32_t lanes = count != nullptr ? static_cast<uint32_t>(count->value) : 0u;
  const bool stereo = m != nullptr && laneStereoOf(*m);  // SL.1: the Lanes / Merge made are of the cable's kind
  const LaneCableEdges edges = laneCableEdges(p, module);
  if (!laneShapeValid(lanes, stereo) || (edges.in.empty() && edges.out.empty()))
    return invalid("Nothing to wrap: no stereo cable enters or leaves this module's lane cable");
  Edit out = makeEdit("Wrap in Lanes / Merge");
  Steps k(p);
  // One Lanes per stereo source, one Merge per lane output (several cables from one port share it), each placed in
  // the group its cable runs in.
  struct Made {
    DeviceId from;
    std::string port;
    TrackId noteSource;
    DeviceId inGroup, group;
  };
  std::vector<Made> made;
  auto moduleFor = [&](const Wire& w, bool entry, DeviceId inGroup, TrackId track, DeviceId& group) -> Status {
    for (const Made& x : made)
      if (x.from == w.from && x.port == w.port && x.noteSource == w.noteSource && x.inGroup == inGroup) {
        group = x.group;
        return ok();
      }
    LaneModuleOptions o;
    o.inGroup = inGroup;
    o.lanes = lanes;
    o.stereo = stereo;
    LaneModuleRoles roles;
    PQ_DOC_TRY(addBlocks(k, out, track, laneModuleBlocks(ids, entry ? LaneModule::Lanes : LaneModule::Merge, o, &roles)));
    group = roles.group;
    made.push_back({w.from, w.port, w.noteSource, inGroup, group});
    // The module's own input: the source's cable (as it was: a track's source keeps where it leaves the lane).
    Wire feed = entry ? w : Wire{};
    feed.id = ids.wire();
    if (!entry) feed.from = w.from, feed.port = w.port;
    feed.to = group;
    feed.param = std::string(kMainPort);
    return k.add(AddWire{feed});
  };
  for (const bool entry : {true, false})
    for (const WireId id : entry ? edges.in : edges.out) {
      const Wire* at = findWire(p, id);
      if (at == nullptr) continue;
      const Wire w = *at;
      // The group the cable runs in: inside a group when it starts at its In terminal or ends at its Out terminal,
      // else where its block on the lane cable's side sits.
      const DeviceId near = entry ? w.to : w.from;
      const DeviceLoc loc = findDevice(p, near);
      if (loc.device == nullptr || loc.track == nullptr) continue;
      const bool inside = entry ? w.param == kGroupOutPort : w.port == kGroupInPort;
      const DeviceId inGroup = inside && isGroupDevice(*loc.device) ? near : loc.device->group;
      PQ_DOC_TRY(k.add(RemoveWire{w.id}));
      DeviceId group;
      PQ_DOC_TRY(moduleFor(w, entry, inGroup, loc.track->id, group));
      Wire on = entry ? Wire{} : w;
      on.id = ids.wire();
      on.from = group;
      on.port = std::string(kMainPort);
      if (entry) on.to = w.to, on.param = w.param, on.law = w.law, on.amount = w.amount, on.bipolar = w.bipolar;
      else on.noteSource = {};
      PQ_DOC_TRY(k.add(AddWire{on}));
    }
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace pq::doc::ops
