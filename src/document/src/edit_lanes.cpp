// FD.2: the lane modules' N (pq/document/edit_ops.h "FD.2"; pq/document/modules.h "lane cables"). FD.3: the Spread's
// shape, seed and N (edit_ops.h "FD.3"). FD.4: the Matrix's N and stage count (edit_ops.h "FD.4").
#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/lanes.h"
#include "pq/document/modules.h"

namespace pq::doc::ops {

using namespace detail;

EditResult setSpread(const Project& p, IdSource& ids, DeviceId module, const SpreadChange& change) {
  const std::optional<SpreadInfo> info = spreadInfo(p, module);
  if (!info) return invalid("not a Spread module");
  const uint32_t lanes = change.lanes.value_or(info->lanes), seed = change.seed.value_or(info->seed);
  const SpreadShape shape = change.shape.value_or(info->shape);
  if (!laneCountValid(lanes)) return invalid("a lane cable has 2, 4, 8 or 16 lanes");
  if (seed > kSpreadMaxSeed) return invalid("a Spread's seed is 0 … " + std::to_string(kSpreadMaxSeed));
  if (static_cast<uint8_t>(shape) > static_cast<uint8_t>(SpreadShape::Scatter)) return invalid("no such Spread shape");
  const Track* track = findDevice(p, module).track;
  Edit out = makeEdit("Spread");
  Steps k(p);
  for (const DeviceId d : info->roles.inner) PQ_DOC_TRY(k.add(RemoveDevice{d}));
  const BlockSet set = spreadInside(ids, module, info->roles.min, info->roles.max, shape, lanes, seed);
  for (const DevicePtr& d : set.devices) {
    PQ_DOC_TRY(k.add(AddDevice{track->id, d, kAppend}));
    out.devices.push_back(d->id);
  }
  for (const Wire& w : set.wires) PQ_DOC_TRY(k.add(AddWire{w}));
  if (lanes != info->lanes) PQ_DOC_TRY(k.add(SetDeviceSetting{module, std::string(kLaneCountSetting), static_cast<double>(lanes)}));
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
  for (const DevicePtr& d : set.devices) {
    PQ_DOC_TRY(k.add(AddDevice{track, d, kAppend}));
    out.devices.push_back(d->id);
  }
  for (const Wire& w : set.wires) PQ_DOC_TRY(k.add(AddWire{w}));
  return ok();
}

// FD.4: the Matrix `info` given `lanes` lanes and `stages` stages (edit_ops.h "FD.4").
EditResult setMatrixShape(const Project& p, IdSource& ids, const MatrixInfo& info, uint32_t lanes, uint32_t stages, const char* label) {
  const DeviceId matrix = info.roles.group;
  const DeviceLoc loc = findDevice(p, matrix);
  const TrackId track = loc.track->id;
  const std::vector<DevicePtr>& list = loc.track->devices;
  Edit out = makeEdit(label);
  Steps k(p);
  const MatrixRoles& r = info.roles;
  if (!info.complete || (lanes == info.lanes && stages == info.stages)) {
    // The whole inside again (a chain that is no longer all there, or the same shape asked again: a hand-edited inside
    // restored): everything inside goes but the Mix and Smear blocks (their values, automation and cables stay).
    bool guardOn = true;
    if (const Device* g = r.guard.valid() ? findDevice(p, r.guard).device : nullptr)
      if (const DeviceValue* v = g->param(kValueParam)) guardOn = v->value >= 0.5;
    for (const Device* d : groupMembers(list, matrix))
      if (d->id != r.mix && d->id != r.smear) PQ_DOC_TRY(k.add(RemoveDevice{d->id}));
    MatrixOptions o;
    o.id = matrix;
    o.lanes = lanes;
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
    PQ_DOC_TRY(k.add(SetDeviceSetting{matrix, std::string(kMatrixStagesSetting), static_cast<double>(stages)}));
    PQ_DOC_TRY(k.add(SetGroupPanel{matrix, std::make_shared<const Panel>(matrixPanel(made))}));
    batchOf(out).commands = std::move(k.commands);
    return out;
  }
  // N: the inside of every Mix and Delays stage again (their groups, and so the cables between the stages, stay).
  if (lanes != info.lanes) {
    for (uint32_t s = 0; s < info.stages; ++s) {
      for (const Device* d : groupMembers(list, r.mixStage[s])) PQ_DOC_TRY(k.add(RemoveDevice{d->id}));
      if (s < stages) PQ_DOC_TRY(addBlocks(k, out, track, matrixMixInside(ids, r.mixStage[s], lanes, r.mix)));
    }
    for (uint32_t s = 0; s + 1 < info.stages; ++s) {
      for (const Device* d : groupMembers(list, r.delayStage[s])) PQ_DOC_TRY(k.add(RemoveDevice{d->id}));
      if (s + 1 < stages) PQ_DOC_TRY(addBlocks(k, out, track, matrixDelayInside(ids, r.delayStage[s], lanes, s + 1, r.smear)));
    }
    PQ_DOC_TRY(k.add(SetDeviceSetting{matrix, std::string(kLaneCountSetting), static_cast<double>(lanes)}));
  }
  if (stages > info.stages) {
    // New stages after the last Mix: every cable out of its main output now starts at the new last Mix.
    const DeviceId last = r.mixStage.back();
    std::vector<Wire> onward;
    for (const Wire& w : wiresOf(p))
      if (w.from == last && w.port == kMainPort && !w.fromNoteSource() && !w.fromMixerOut()) onward.push_back(w);
    for (const Wire& w : onward) PQ_DOC_TRY(k.add(RemoveWire{w.id}));
    DeviceId at = last;
    for (uint32_t s = info.stages + 1; s <= stages; ++s) {
      const DeviceId d = ids.device(), m = ids.device();
      BlockSet groups;
      groups.devices.push_back(matrixStageGroup(d, matrix, MatrixRole::DelayStage, s - 1));
      groups.devices.push_back(matrixStageGroup(m, matrix, MatrixRole::MixStage, s));
      PQ_DOC_TRY(addBlocks(k, out, track, groups));
      PQ_DOC_TRY(addBlocks(k, out, track, matrixDelayInside(ids, d, lanes, s - 1, r.smear)));
      PQ_DOC_TRY(addBlocks(k, out, track, matrixMixInside(ids, m, lanes, r.mix)));
      PQ_DOC_TRY(k.add(AddWire{rewired(ids, Wire{}, at, kMainPort, d, kMainPort)}));
      PQ_DOC_TRY(k.add(AddWire{rewired(ids, Wire{}, d, kMainPort, m, kMainPort)}));
      at = m;
    }
    for (const Wire& w : onward) PQ_DOC_TRY(k.add(AddWire{rewired(ids, w, at, kMainPort, w.to, w.param)}));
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
  return setMatrixShape(p, ids, *info, laneCountValid(info->lanes) ? info->lanes : kDefaultLaneCount, stages, "Matrix Stages");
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

EditResult setLaneCount(const Project& p, IdSource& ids, DeviceId module, uint32_t lanes) {
  if (const std::optional<MatrixInfo> matrix = matrixInfo(p, module)) {  // FD.4
    if (!laneCountValid(lanes)) return invalid("a lane cable has 2, 4, 8 or 16 lanes");
    return setMatrixShape(p, ids, *matrix, lanes, matrix->stages, "Lane Count");
  }
  if (spreadInfo(p, module)) {  // FD.3: the same N chip
    SpreadChange c;
    c.lanes = lanes;
    return setSpread(p, ids, module, c);
  }
  const std::optional<LaneModuleInfo> info = laneModuleInfo(p, module);
  if (!info) return invalid("not a lane module (Lanes, Merge, Unpack, Pack, Matrix)");
  if (!laneCountValid(lanes)) return invalid("a lane cable has 2, 4, 8 or 16 lanes");
  const Track* track = findDevice(p, module).track;
  Edit out = makeEdit("Lane Count");
  Steps k(p);
  // The lane blocks that stay keep their cables (Unpack's outputs, Pack's inputs); everything else inside is rebuilt.
  const bool jacks = info->kind == LaneModule::Unpack || info->kind == LaneModule::Pack;
  std::vector<DeviceId> keep;
  if (jacks) keep.assign(info->roles.lane.begin(), info->roles.lane.begin() + std::min<size_t>(info->roles.lane.size(), lanes));
  for (const DeviceId d : info->roles.lane)
    if (std::find(keep.begin(), keep.end(), d) == keep.end()) PQ_DOC_TRY(k.add(RemoveDevice{d}));
  for (const DeviceId d : info->roles.inner) PQ_DOC_TRY(k.add(RemoveDevice{d}));
  LaneModuleRoles roles;
  const BlockSet set = laneModuleInside(ids, info->kind, module, lanes, keep, &roles);
  for (const DevicePtr& d : set.devices) {
    PQ_DOC_TRY(k.add(AddDevice{track->id, d, kAppend}));
    out.devices.push_back(d->id);
  }
  for (const Wire& w : set.wires) PQ_DOC_TRY(k.add(AddWire{w}));
  PQ_DOC_TRY(k.add(SetDeviceSetting{module, std::string(kLaneCountSetting), static_cast<double>(lanes)}));
  PQ_DOC_TRY(k.add(SetGroupPanel{module, std::make_shared<const Panel>(laneModulePanel(info->kind, module, lanes, roles.lane))}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace pq::doc::ops
