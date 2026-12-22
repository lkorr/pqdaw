// MB.1: the Multiband Split's band count (pq/document/edit_ops.h "MB.1"; pq/document/modules.h "the Multiband Split").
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

EditResult setMultibandBands(const Project& p, IdSource& ids, DeviceId group, uint32_t bands) {
  const std::optional<MultibandInfo> info = multibandInfo(p, group);
  if (!info) return invalid("not a Multiband Split");
  if (bands < 2 || bands > kMultibandMaxBands) return invalid("a Multiband Split has 2 … 5 bands");
  Edit out = makeEdit("Multiband Bands");
  if (bands == info->bands) return out;
  const DeviceLoc loc = findDevice(p, group);
  // The bands and crossovers by position (lowest first): a crossover's id (none: a new one) and its frequency now.
  struct Cross {
    DeviceId id;
    double hz;
  };
  std::vector<Cross> cross;
  for (uint32_t c = 0; c + 1 < info->bands; ++c) {
    const Device* d = findDevice(p, info->crossover[c]).device;
    cross.push_back({info->crossover[c], d != nullptr ? valueBlockUnits(*d) : dsp::crossoverDefaultHz(info->bands, c)});
  }
  std::vector<MultibandBand> band(info->band.begin(), info->band.begin() + info->bands);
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
  MultibandInfo keep;
  keep.group = group;
  keep.slope = info->slope;
  std::vector<double> hz;
  for (size_t c = 0; c < cross.size(); ++c) keep.crossover[c] = cross[c].id, hz.push_back(cross[c].hz);
  for (size_t b = 0; b < band.size(); ++b) keep.band[b] = band[b];
  auto kept = [&](DeviceId d) {
    if (d == keep.slope) return true;
    for (const DeviceId c : keep.crossover)
      if (c.valid() && c == d) return true;
    for (const MultibandBand& b : keep.band)
      if (b.valid() && b.group == d) return true;
    return false;
  };
  // Everything directly inside that is not kept goes (the cables with it): the wiring is built again; a removed band's
  // group takes its members first.
  Steps k(p);
  std::vector<DeviceId> gone;
  for (const DevicePtr& d : loc.list())
    if (d->group == group && !kept(d->id) && isGroupDevice(*d))
      for (const Device* m : groupMembersDeep(loc.list(), d->id)) gone.push_back(m->id);
  for (const DevicePtr& d : loc.list())
    if (d->group == group && !kept(d->id)) gone.push_back(d->id);
  // (The cables into Out from kept bands go too: the inside wires every band into Out again.)
  for (const Wire& w : wiresOf(p))
    if (w.to == group && w.param == kGroupOutPort && kept(w.from)) PQ_DOC_TRY(k.add(RemoveWire{w.id}));
  PQ_DOC_TRY(k.removeAll(gone));
  MultibandInfo roles;
  const BlockSet set = multibandInside(ids, group, bands, &keep, roles, hz);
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
  PQ_DOC_TRY(k.add(SetDeviceSetting{group, std::string(kMultibandBandsSetting), static_cast<double>(bands)}));
  PQ_DOC_TRY(k.add(SetGroupPanel{group, std::make_shared<const Panel>(multibandPanel(roles))}));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace pq::doc::ops
