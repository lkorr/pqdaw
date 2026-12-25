// MB.1: the Multiband Split's band count (pq/document/edit_ops.h "MB.1"; pq/document/modules.h "the Multiband Split"), and MC.1:
// the Multiband Compressor's, which is the same group with a Dynamics group in every band.
#include <algorithm>
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
#include "pq/dsp/crossover.h"

namespace pq::doc::ops {

using namespace detail;

namespace {

// The bands and crossovers by position (lowest first): a crossover's id (none: a new one) and its frequency now.
struct Cross {
  DeviceId id;
  double hz;
};
struct Layout {
  std::vector<Cross> cross;
  std::vector<MultibandBand> band;
};
Layout layoutOf(const Project& p, const MultibandInfo& info) {
  Layout l;
  for (uint32_t c = 0; c + 1 < info.bands; ++c) {
    const Device* d = findDevice(p, info.crossover[c]).device;
    l.cross.push_back({info.crossover[c], d != nullptr ? valueBlockUnits(*d) : dsp::crossoverDefaultHz(info.bands, c)});
  }
  l.band.assign(info.band.begin(), info.band.begin() + info.bands);
  return l;
}

// The group with the bands and crossovers of `to` (those without an id are new).
EditResult relaid(const Project& p, IdSource& ids, const MultibandInfo& info, const Layout& to, const char* label);

}  // namespace

EditResult setMultibandBands(const Project& p, IdSource& ids, DeviceId group, uint32_t bands) {
  std::optional<MultibandInfo> info = multibandInfo(p, group);
  if (!info) return invalid("not a Multiband Split");
  if (bands < 2 || bands > kMultibandMaxBands) return invalid("a Multiband Split has 2 … 5 bands");
  if (bands == info->bands) return makeEdit("Multiband Bands");
  if (info->dynamics) multibandMeters(p, *info);
  Layout to = layoutOf(p, *info);
  std::vector<Cross>& cross = to.cross;
  std::vector<MultibandBand>& band = to.band;
  while (band.size() < bands) {
    // Add: split the widest band (in octaves; the outer ones bounded at 20 Hz / 20 kHz) at its log-centre; the split
    // band keeps its group as the lower half, the new band (a fresh group) is the upper half.
    size_t widest = 0;
    double most = -1.0, lo = 0.0, hi = 0.0;
    for (size_t b = 0; b < band.size(); ++b) {
      const double l = b == 0 ? dsp::kCrossoverMinHz : cross[b - 1].hz;
      const double h = b + 1 == band.size() ? dsp::kCrossoverMaxHz : cross[b].hz;
      const double w = std::log2(h / l);
      if (w > most) most = w, widest = b, lo = l, hi = h;
    }
    double f = std::sqrt(lo * hi);
    if (hi / lo >= dsp::kCrossoverSpacing * dsp::kCrossoverSpacing)
      f = std::clamp(f, lo * dsp::kCrossoverSpacing, hi / dsp::kCrossoverSpacing);
    cross.insert(cross.begin() + static_cast<std::ptrdiff_t>(widest), Cross{DeviceId{}, f});
    band.insert(band.begin() + static_cast<std::ptrdiff_t>(widest) + 1, MultibandBand{});
  }
  while (band.size() > bands) {  // Remove: the top band and the highest crossover (both go below: not kept).
    band.pop_back();
    cross.pop_back();
  }
  return relaid(p, ids, *info, to, "Multiband Bands");
}

EditResult removeMultibandBand(const Project& p, IdSource& ids, DeviceId group, uint32_t band) {
  std::optional<MultibandInfo> info = multibandInfo(p, group);
  if (!info) return invalid("not a Multiband Split");
  if (band >= info->bands) return invalid("no such band");
  if (info->bands <= 2) return invalid("a Multiband Split has at least two bands");
  if (info->dynamics) multibandMeters(p, *info);
  Layout to = layoutOf(p, *info);
  to.band.erase(to.band.begin() + static_cast<std::ptrdiff_t>(band));
  to.cross.erase(to.cross.begin() + static_cast<std::ptrdiff_t>(band == 0 ? 0 : band - 1));
  return relaid(p, ids, *info, to, "Remove Band");
}

namespace {

EditResult relaid(const Project& p, IdSource& ids, const MultibandInfo& info, const Layout& to, const char* label) {
  const DeviceId group = info.group;
  const auto bands = static_cast<uint32_t>(to.band.size());
  const std::vector<Cross>& cross = to.cross;
  const std::vector<MultibandBand>& band = to.band;
  Edit out = makeEdit(label);
  const DeviceLoc loc = findDevice(p, group);
  MultibandInfo keep;
  keep.group = group;
  keep.slope = info.slope;
  keep.dynamics = info.dynamics;
  keep.amount = info.amount, keep.time = info.time, keep.knee = info.knee, keep.detector = info.detector, keep.output = info.output;
  std::vector<double> hz;
  for (size_t c = 0; c < cross.size(); ++c) keep.crossover[c] = cross[c].id, hz.push_back(cross[c].hz);
  for (size_t b = 0; b < band.size(); ++b) keep.band[b] = band[b];
  auto kept = [&](DeviceId d) {
    if (d == keep.slope) return true;
    for (const DeviceId g : {keep.amount, keep.time, keep.knee, keep.detector, keep.output})  // MC.1
      if (g.valid() && g == d) return true;
    if (const Device* x = findDevice(p, d).device; x != nullptr && isGroupMixBlock(*x)) return true;  // the strip's Mix
    for (const DeviceId c : keep.crossover)
      if (c.valid() && c == d) return true;
    for (const MultibandBand& b : keep.band)
      if (b.valid() && b.group == d) return true;
    return false;
  };
  // Everything directly inside that is not kept goes (the cables with it): the wiring is built again; a removed band's
  // group takes its members first (MC.1: the innermost ones before the group they are in).
  Steps k(p);
  std::vector<DeviceId> gone;
  for (const DevicePtr& d : loc.list())
    if (d->group == group && !kept(d->id) && isGroupDevice(*d))
    {
      const std::vector<const Device*> inside = groupMembersDeep(loc.list(), d->id);
      for (auto m = inside.rbegin(); m != inside.rend(); ++m) gone.push_back((*m)->id);
    }
  for (const DevicePtr& d : loc.list())
    if (d->group == group && !kept(d->id)) gone.push_back(d->id);
  // (The cables into Out from kept bands go too: the inside wires every band into Out again.)
  for (const Wire& w : wiresOf(p))
    if (w.to == group && w.param == kGroupOutPort && kept(w.from)) PQ_DOC_TRY(k.add(RemoveWire{w.id}));
  PQ_DOC_TRY(k.removeAll(gone));
  MultibandInfo roles;
  const BlockSet set = multibandInside(ids, group, bands, &keep, roles, hz, info.dynamics);
  PQ_DOC_TRY(k.addBlocks(loc.track->id, set));
  for (const DevicePtr& d : set.devices)
    if (d->group == group) out.devices.push_back(d->id);
  // The kept blocks' positions and labels for the new count.
  auto relabel = [&](DeviceId d, MultibandRole r, uint32_t pos, const std::string& name) -> Status {
    const Device* dev = findDevice(p, d).device;
    if (dev == nullptr) return ok();
    const double want = static_cast<double>(static_cast<uint32_t>(r) + pos);
    const DeviceValue* v = dev->setting(kMultibandRoleSetting);
    if (v == nullptr || v->value != want) PQ_DOC_TRY(k.add(SetDeviceSetting{d, std::string(kMultibandRoleSetting), want}));
    if (dev->name != name) PQ_DOC_TRY(k.add(RenameDevice{d, name}));
    return ok();
  };
  for (uint32_t c = 0; c + 1 < bands; ++c)
    if (keep.crossover[c].valid()) PQ_DOC_TRY(relabel(keep.crossover[c], MultibandRole::Crossover, c, multibandCrossoverName(c)));
  for (uint32_t b = 0; b < bands; ++b)
    if (keep.band[b].valid())
      PQ_DOC_TRY(relabel(keep.band[b].group, MultibandRole::Band, b, std::string(multibandName(multibandNameIndex(bands, b)))));
  for (uint32_t b = 0; b < bands; ++b)  // MC.1: a kept band's Dynamics takes the colour of its new name
    if (const MultibandBand& kb = keep.band[b]; kb.dynamics.valid())
      if (const Device* g = findDevice(p, kb.group).device; g != nullptr && g->name != multibandName(multibandNameIndex(bands, b)))
        PQ_DOC_TRY(k.add(SetGroupPanel{kb.dynamics, std::make_shared<const Panel>(multibandDynamicsPanel(kb, multibandNameIndex(bands, b)))}));
  PQ_DOC_TRY(k.add(SetDeviceSetting{group, std::string(kMultibandBandsSetting), static_cast<double>(bands)}));
  PQ_DOC_TRY(k.add(SetGroupPanel{group, std::make_shared<const Panel>(multibandPanel(roles))}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace

}  // namespace pq::doc::ops
