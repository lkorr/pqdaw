// EQ.3: the EQ's band ops (pq/document/edit_ops.h "EQ.3"; pq/document/modules.h "the band and the EQ").
#include <algorithm>
#include <charconv>
#include <cmath>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/core/automation_curve.h"
#include "pq/document/lanes.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_eq_brush.h"
#include "pq/document/edit_modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/paint_eq.h"

namespace pq::doc::ops {

using namespace detail;

Status detail::setUnits(Steps& k, DeviceId block, double value) {
  const Device* d = findDevice(k.doc(), block).device;
  if (d == nullptr || d->curve(kValueParam) == nullptr) return notFound("value block not found");
  const dsp::Curve& c = *d->curve(kValueParam);
  const DeviceValue* now = d->param(kValueParam);
  const double pos = dsp::curvePosition(c, dsp::curveOutput(c, value), now != nullptr ? now->value : 0.0);
  if (now != nullptr && now->value == pos) return ok();
  return k.add(SetDeviceParam{block, std::string(kValueParam), pos});
}

namespace {

Wire seriesWire(IdSource& ids, DeviceId from, std::string_view port, DeviceId to, std::string_view param) {
  Wire w;
  w.id = ids.wire();
  w.from = from;
  w.port = std::string(port);
  w.to = to;
  w.param = std::string(param);
  w.law = WireLaw::Raw;
  return w;
}

// Chain `chain`'s series made again (k.doc()): its main-port wires between its In terminal, its direct members and its
// Out terminal removed, then In → bands → Out (an empty list: In → Out). Every other wire stays.
Status relaySeries(Steps& k, IdSource& ids, DeviceId chain, const std::vector<DeviceId>& bands) {
  const DeviceLoc loc = findDevice(k.doc(), chain);
  if (loc.track == nullptr) return notFound("chain not found");
  auto member = [&](DeviceId d) {
    for (const DevicePtr& x : loc.track->devices)
      if (x->id == d) return x->group == chain;
    return false;
  };
  std::vector<WireId> gone;
  for (const Wire& w : wiresOf(k.doc())) {
    if (w.toMixer() || w.fromNoteSource()) continue;
    const bool fromOk = (w.from == chain && w.port == kGroupInPort) || (w.port == kMainPort && member(w.from));
    const bool toOk = (w.to == chain && w.param == kGroupOutPort) || (w.param == kMainPort && member(w.to));
    if (fromOk && toOk) gone.push_back(w.id);
  }
  for (const WireId w : gone) PQ_DOC_TRY(k.add(RemoveWire{w}));
  DeviceId at = chain;
  std::string_view port = kGroupInPort;
  for (const DeviceId b : bands) {
    PQ_DOC_TRY(k.add(AddWire{seriesWire(ids, at, port, b, kMainPort)}));
    at = b;
    port = kMainPort;
  }
  return k.add(AddWire{seriesWire(ids, at, port, chain, kGroupOutPort)});
}

// The EQ's band strip laid out again for its bands now (one SetGroupPanel; nothing when it is unchanged).
Status relayPanel(Steps& k, DeviceId eq) {
  const std::optional<EqInfo> e = eqInfo(k.doc(), eq);
  if (!e) return notFound("EQ not found");
  const Device* g = findDevice(k.doc(), eq).device;
  const Panel before = g->panel ? *g->panel : Panel{};
  Panel after = layEqStrip(before, e->bands);
  if (after == before) return ok();
  return k.add(SetGroupPanel{eq, std::make_shared<const Panel>(std::move(after))});
}

std::vector<DeviceId> groupsOf(const std::vector<BandInfo>& bands) {
  std::vector<DeviceId> out;
  for (const BandInfo& b : bands) out.push_back(b.group);
  return out;
}

// `as`: kStereoInputSetting's value; 0: none.
Status declareInput(Steps& k, DeviceId group, double as) {
  const Device* g = findDevice(k.doc(), group).device;
  if (g == nullptr) return ok();
  const DeviceValue* now = g->setting(kStereoInputSetting);
  if ((now != nullptr ? now->value : 0.0) == as) return ok();
  return k.add(SetDeviceSetting{group, std::string(kStereoInputSetting), as != 0.0 ? std::optional<double>(as) : std::nullopt});
}
// How `eq` reads its input (lanes.h kStereoInputSetting): as a stereo pair in L/R and M/S (BR25.A: mono lanes are merged before it), as one or as
// mono lanes each by itself while a band is dynamic (VS.11). Only the EQ declares it, never a band inside: it runs once per
// stereo lane as a whole.
Status declareInput(Steps& k, DeviceId eq) {
  const std::optional<EqInfo> e = eqInfo(k.doc(), eq);
  if (!e) return notFound("EQ not found");
  const Device* mode = findDevice(k.doc(), e->mode).device;
  bool dynamic = false;
  for (const std::vector<BandInfo>& bands : e->bands)
    for (const BandInfo& b : bands) {
      dynamic = dynamic || b.isDynamic;
      if (b.listen.valid()) PQ_DOC_TRY(declareInput(k, b.group, 0.0));
    }
  return declareInput(k, eq, mode != nullptr && valueBlockUnits(*mode) >= 0.5 ? 1.0 : dynamic ? kPairOrMonoLanes : 0.0);
}
// VS.11 (modules_eq.h "DYNAMIC BAND"): every band of `eq` that can listen hears its chain's In: the cable is laid where it is
// missing (a band just made dynamic, one copied into the chain). A band that is static again keeps its own: it costs nothing.
Status layListening(Steps& k, IdSource& ids, DeviceId eq) {
  const std::optional<EqInfo> e = eqInfo(k.doc(), eq);
  if (!e) return notFound("EQ not found");
  for (uint32_t c = 0; c < 2; ++c)
    for (const BandInfo& b : e->bands[c]) {
      if (!b.listen.valid()) continue;
      const WireList& wires = wiresOf(k.doc());
      if (std::none_of(wires.begin(), wires.end(), [&](const Wire& w) { return !w.toMixer() && w.to == b.listen && w.param == kMainPort && !w.normal; }))
        PQ_DOC_TRY(k.add(AddWire{seriesWire(ids, e->chain[c], kGroupInPort, b.listen, kMainPort)}));
    }
  return ok();
}

double frequencyOf(const Project& p, const BandInfo& b) {
  const Device* f = findDevice(p, b.frequency).device;
  return f != nullptr ? valueBlockUnits(*f) : 0.0;
}

bool soloed(const Project& p, DeviceId band) {
  const Device* d = findDevice(p, band).device;
  const DeviceValue* v = d != nullptr ? d->setting(kBandSoloSetting) : nullptr;
  return v != nullptr && v->value != 0.0;
}

// Every band of the chain holding a restore state gets it back (the solo released).
Status releaseSolo(Steps& k, const std::vector<BandInfo>& bands) {
  for (const BandInfo& b : bands) {
    const Device* d = findDevice(k.doc(), b.group).device;
    if (d == nullptr) continue;
    if (const DeviceValue* r = d->setting(kSoloRestoreSetting)) {
      const bool on = r->value != 0.0;
      PQ_DOC_TRY(k.add(SetDeviceSetting{b.group, std::string(kSoloRestoreSetting), std::nullopt}));
      if (d->active != on) PQ_DOC_TRY(k.add(SetDeviceActive{b.group, on}));
    }
    if (d->setting(kBandSoloSetting) != nullptr)
      PQ_DOC_TRY(k.add(SetDeviceSetting{b.group, std::string(kBandSoloSetting), std::nullopt}));
  }
  return ok();
}

Result<std::pair<EqInfo, uint32_t>> bandAt(const Project& p, DeviceId band) {
  std::optional<std::pair<EqInfo, uint32_t>> e = eqOfBand(p, band);
  if (!e) return invalid("not a band of an EQ");
  return std::move(*e);
}

}  // namespace

namespace {

// VS.11: band `band` was made dynamic or static (or got a type that is): how many Stages it may have, what its input declares, its
// own panel, its EQ's strip.
Status showDynamics(Steps& k, DeviceId band) {
  const std::optional<BandInfo> b = bandInfo(k.doc(), band);
  if (!b) return notFound("band not found");
  if (const Device* s = findDevice(k.doc(), b->stages).device; s != nullptr && s->curve(kValueParam) != nullptr) {
    const dsp::Curve range = bandStagesCurve(b->isDynamic);
    if (const double now = valueBlockUnits(*s); !(*s->curve(kValueParam) == range)) {
      PQ_DOC_TRY(k.add(SetParamCurve{b->stages, std::string(kValueParam), range}));
      PQ_DOC_TRY(setUnits(k, b->stages, b->isDynamic ? 1.0 : now));
    }
  }
  const Device* g = findDevice(k.doc(), band).device;
  if (g->panel) {
    Panel after = layBandPanel(*g->panel, *b);
    if (!(after == *g->panel)) PQ_DOC_TRY(k.add(SetGroupPanel{band, std::make_shared<const Panel>(std::move(after))}));
  }
  if (const std::optional<std::pair<EqInfo, uint32_t>> at = eqOfBand(k.doc(), band)) {
    PQ_DOC_TRY(declareInput(k, at->first.group));
    return relayPanel(k, at->first.group);
  }
  return declareInput(k, band, b->isDynamic ? kPairOrMonoLanes : 0.0);  // (alone: it declares its input itself)
}

}  // namespace

namespace {
// "Band n" for a new band of `e`: one more than there are, or than the highest there is (after one was deleted two had the same name).
std::string nextBandName(const Project& p, const EqInfo& e) {
  size_t n = e.bands[0].size() + e.bands[1].size();
  for (const std::vector<BandInfo>& chain : e.bands)
    for (const BandInfo& b : chain)
      if (const Device* d = findDevice(p, b.group).device; d != nullptr && d->name.starts_with("Band ")) {
        size_t have = 0;
        const char* end = d->name.data() + d->name.size();
        if (const auto [at, bad] = std::from_chars(d->name.data() + 5, end, have); bad == std::errc{} && at == end && have < 1000) n = std::max(n, have);
      }
  return "Band " + std::to_string(n + 1);
}
}  // namespace

EditResult addBand(const Project& p, IdSource& ids, DeviceId eq, uint32_t chain, uint32_t type, double freqHz, double gainDb) {
  const std::optional<EqInfo> e = eqInfo(p, eq);
  if (!e) return invalid("not an EQ");
  if (chain > 1) return invalid("an EQ has chains A and B");
  if (type > 7) return invalid("a band's type is 0 … 7");
  if (!std::isfinite(freqHz) || !std::isfinite(gainDb)) return invalid("a band's frequency and gain are finite");
  if (e->bands[chain].size() >= kMaxBandsPerChain) return invalid("A chain holds at most " + std::to_string(kMaxBandsPerChain) + " bands");
  const Track* track = findDevice(p, eq).track;
  Edit out = makeEdit("Add Band");
  Steps k(p);
  EqBandOptions bo;
  bo.inGroup = e->chain[chain];
  bo.type = type;
  bo.freqHz = std::clamp(freqHz, 0.0, kBandMaxHz);
  bo.gainDb = std::clamp(gainDb, -24.0, 24.0);
  bo.name = nextBandName(p, *e);
  const BlockSet set = eqBandBlocks(ids, bo);
  const DeviceId band = set.devices.front()->id;
  PQ_DOC_TRY(k.addBlocks(track->id, set));
  std::vector<DeviceId> order = groupsOf(e->bands[chain]);
  size_t at = 0;
  while (at < e->bands[chain].size() && frequencyOf(p, e->bands[chain][at]) <= bo.freqHz) ++at;
  order.insert(order.begin() + static_cast<std::ptrdiff_t>(at), band);
  PQ_DOC_TRY(relaySeries(k, ids, e->chain[chain], order));
  // A band added to a soloed chain is held off like the others.
  for (const BandInfo& b : e->bands[chain])
    if (soloed(p, b.group)) {
      PQ_DOC_TRY(k.add(SetDeviceSetting{band, std::string(kSoloRestoreSetting), 1.0}));
      PQ_DOC_TRY(k.add(SetDeviceActive{band, false}));
      break;
    }
  PQ_DOC_TRY(relayPanel(k, eq));
  out.devices.push_back(band);
  for (const DevicePtr& d : set.devices)
    if (d->id != band) out.devices.push_back(d->id);
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult removeBand(const Project& p, IdSource& ids, DeviceId band) {
  Result<std::pair<EqInfo, uint32_t>> at = bandAt(p, band);
  if (!at) return std::move(at).error();
  const auto& [e, c] = *at;
  Edit out = makeEdit("Delete Band");
  Steps k(p);
  if (soloed(p, band)) PQ_DOC_TRY(releaseSolo(k, e.bands[c]));
  PQ_DOC_TRY(k.add(RemoveDevice{band}));
  std::vector<DeviceId> order;
  for (const BandInfo& b : e.bands[c])
    if (b.group != band) order.push_back(b.group);
  PQ_DOC_TRY(relaySeries(k, ids, e.chain[c], order));
  PQ_DOC_TRY(declareInput(k, e.group));
  PQ_DOC_TRY(relayPanel(k, e.group));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

namespace {
// Band `band` of `e` again, for its own chain or another one (`chain`), which it is in but not on the way of yet (relaySeries): its blocks,
// the cables into it from outside, but for the series' (what it hears, what moves it; into another chain not that from its own chain's In:
// layListening lays the other one's), and its lanes. `whole`: those of its Frequency, Q, Gain and Threshold too. `from`: the document the
// band is in, k's or the one before k's steps.
Result<DeviceId> bandAgain(Steps& k, const Project& from, IdSource& ids, const EqInfo& e, DeviceId band, DeviceId chain, bool whole, bool renamed) {
  const Track& track = *findDevice(from, band).track;
  const TrackId on = track.id;
  const DeviceId home = findDevice(from, band).device->group;
  const DeviceId one[] = {band};
  const Result<BlockSet> set = copyBlocks(from, one);
  if (!set) return set.error();
  std::vector<std::pair<DeviceId, DeviceId>> blocks;
  BlockSet fresh = remapBlocks(*set, ids, &blocks);
  const auto copied = [](const auto& all, auto id) {
    const auto x = std::find_if(all.begin(), all.end(), [&](const auto& m) { return m.first == id; });
    return x != all.end() ? x->second : decltype(id){};
  };
  std::vector<std::pair<WireId, WireId>> cables;
  for (size_t i = 0; i < fresh.wires.size(); ++i) cables.emplace_back(set->wires[i].id, fresh.wires[i].id);  // (remapBlocks keeps the order)
  for (const Wire& w : wiresOf(from)) {
    if (w.toMixer() || w.toRecordInput() || (w.to == band && w.param == kMainPort) || !copied(blocks, w.to).valid() || copied(blocks, w.from).valid()) continue;
    if ((chain != home && w.from == home) || (w.from.valid() && findDevice(k.doc(), w.from).device == nullptr)) continue;
    Wire x = w;
    x.id = ids.wire();
    x.to = copied(blocks, w.to);
    x.tap.reset();
    x.route.clear();
    cables.emplace_back(w.id, x.id);
    fresh.wires.push_back(std::move(x));
  }
  const BandInfo own = *bandInfo(from, band);
  fresh.lanes.clear();  // (which ones is decided here: the user's too, and not always the strokes)
  for (const LanePtr& l : track.lanes) {
    if (!isDeviceParamKind(l->param.kind) || l->points.empty()) continue;
    const bool cable = l->param.kind == ParamKind::WireAmount;
    const DeviceId of = cable ? DeviceId{} : DeviceId{l->param.owner};
    if (!whole && of.valid() && (of == own.frequency || of == own.q || of == own.gain || of == own.threshold)) continue;
    const uint32_t to = cable ? copied(cables, WireId{l->param.owner}).value : copied(blocks, of).value;
    if (to != 0) fresh.lanes.push_back(laneAgain(*l, ids, to));
  }
  auto top = std::make_shared<Device>(*fresh.devices.front());
  top->group = chain;
  if (renamed && top->name.starts_with("Band ")) top->name = nextBandName(k.doc(), e);  // (addBand's; the user's own stays)
  const DeviceId copy = top->id;
  fresh.devices.front() = std::move(top);
  PQ_DOC_TRY(k.addBlocks(on, fresh));
  return copy;
}
}  // namespace

Result<DeviceId> detail::copyBand(Steps& k, IdSource& ids, DeviceId band) {
  const Result<std::pair<EqInfo, uint32_t>> at = bandAt(k.doc(), band);
  if (!at) return at.error();
  const auto& [e, c] = *at;
  if (e.bands[c].size() >= kMaxBandsPerChain) return invalid("A chain holds at most " + std::to_string(kMaxBandsPerChain) + " bands");
  const Result<DeviceId> copy = bandAgain(k, k.doc(), ids, e, band, e.chain[c], false, true);
  if (!copy) return copy.error();
  std::vector<DeviceId> order = groupsOf(e.bands[c]);
  order.insert(std::find(order.begin(), order.end(), band) + 1, *copy);
  PQ_DOC_TRY(relaySeries(k, ids, e.chain[c], order));
  PQ_DOC_TRY(relayPanel(k, e.group));
  return copy;
}

Status detail::moveBands(Steps& k, IdSource& ids, DeviceId into, DeviceId from) {
  const std::optional<EqInfo> a = eqInfo(k.doc(), into), b = eqInfo(k.doc(), from);
  if (!a || !b) return notFound("EQ not found");
  if (a->bands[0].size() + b->bands[0].size() > kMaxBandsPerChain) return invalid("A chain holds at most " + std::to_string(kMaxBandsPerChain) + " bands");
  const auto output = [&](const EqInfo& e) {
    const Device* d = findDevice(k.doc(), e.output).device;
    return d != nullptr ? valueBlockUnits(*d) : 0.0;
  };
  const double db = output(*b);
  PQ_DOC_TRY(releaseSolo(k, a->bands[0]));
  PQ_DOC_TRY(releaseSolo(k, b->bands[0]));
  std::vector<DeviceId> order = groupsOf(a->bands[0]);
  PQ_DOC_TRY(relaySeries(k, ids, b->chain[0], {}));  // (its bands off its way: they come without the cables between them)
  for (const BandInfo& band : b->bands[0]) {
    const auto named = [&](DeviceId x) { return findDevice(k.doc(), x).device->name == findDevice(k.doc(), band.group).device->name; };
    if (findDevice(k.doc(), band.group).device->name.starts_with("Band ") && std::any_of(order.begin(), order.end(), named))
      PQ_DOC_TRY(k.add(RenameDevice{band.group, nextBandName(k.doc(), *eqInfo(k.doc(), into))}));  // (addBand's; the user's own stays)
    PQ_DOC_TRY(k.add(SetDeviceGroup{band.group, a->chain[0]}));
    order.push_back(band.group);
  }
  PQ_DOC_TRY(relaySeries(k, ids, a->chain[0], order));
  PQ_DOC_TRY(detach(k, ids, nullptr, from));
  PQ_DOC_TRY(k.add(RemoveDevice{from}));
  if (db != 0.0) PQ_DOC_TRY(setUnits(k, a->output, output(*a) + db));
  PQ_DOC_TRY(layListening(k, ids, into));
  PQ_DOC_TRY(declareInput(k, into));
  return relayPanel(k, into);
}

namespace {
EqMode modeOf(const Project& p, const EqInfo& e) {
  const Device* mode = findDevice(p, e.mode).device;
  return mode != nullptr ? static_cast<EqMode>(std::clamp(std::lround(valueBlockUnits(*mode)), 0l, 2l)) : EqMode::Stereo;
}
// Both sides of `eq` do the same: the bands an EQ brush painted, or (`all`) all of them. A band that a cable moves, or that was rebuilt
// inside, is not looked into: no.
bool sidesAlike(const Project& p, DeviceId eq, bool all) {
  PaintEq bands[2];
  for (uint32_t c = 0; c < 2; ++c) {
    const std::optional<PaintEq> side = paintEqSide(p, eq, c);
    if (!side) return false;
    for (const PaintBand& b : side->bands) {
      if (!all && !b.strokes) continue;
      if (b.moved) return false;
      bands[c].bands.push_back(b);
    }
  }
  return bands[0] == bands[1];
}
}  // namespace

EditResult detail::withStrokes(const Project& p, IdSource& ids, DeviceId eq, EditResult e, std::string* also) {
  const std::optional<EqInfo> was = eqInfo(p, eq);
  if (!e || !was) return e;
  std::vector<DeviceId> painted[2];
  for (uint32_t c = 0; c < 2; ++c)
    for (const BandInfo& b : was->bands[c])
      if (findDevice(p, b.group).device->setting(kBandStrokesSetting) != nullptr) painted[c].push_back(b.group);
  if (painted[0].empty() && painted[1].empty()) return e;
  Steps k(p);
  PQ_DOC_TRY(k.add(e));
  std::optional<EqInfo> now = eqInfo(k.doc(), eq);
  if (!now) return e;
  constexpr const char* kModes[] = {"Stereo", "L/R", "M/S"};
  constexpr const char* kSides[][2] = {{"", ""}, {"L", "R"}, {"M", "S"}};
  const EqMode had = modeOf(p, *was);
  EqMode has = modeOf(k.doc(), *now);
  uint32_t of[2] = {0, 0};  // whose strokes each side gets (edit_paths.h)
  if (had != EqMode::Stereo && !sidesAlike(p, eq, false)) {
    if (has != had && (has == EqMode::Stereo || sidesAlike(k.doc(), eq, true))) {
      if (has == EqMode::Stereo)
        for (const BandInfo& b : now->bands[1]) PQ_DOC_TRY(k.add(removeBand(k.doc(), ids, b.group)));  // (nobody hears them in the preset)
      PQ_DOC_TRY(k.add(setEqMode(k.doc(), ids, eq, had)));
      now = eqInfo(k.doc(), eq);
      has = had;
      if (also != nullptr) *also = std::string("The EQ stays in ") + kModes[static_cast<size_t>(had)] + ", with the preset on both sides: the painted strokes differ between them.";
    }
    if (has == had) {
      of[1] = 1;
    } else {
      const auto strokes = [&](uint32_t c) {
        const std::optional<PaintEq> side = paintEqSide(p, eq, c);
        return side ? paintedStrokes(*side).size() : painted[c].size();
      };
      const uint32_t first = strokes(0) != 0 ? 0u : 1u;
      const char* const* sides = kSides[static_cast<size_t>(had)];
      of[0] = of[1] = first;
      if (also != nullptr && strokes(first) != 0) {
        *also = std::string("The EQ is in ") + kModes[static_cast<size_t>(has)] + " now, its strokes were painted in " + kModes[static_cast<size_t>(had)] + ": those of " + sides[first] + " act on both sides";
        if (const size_t lost = strokes(1 - first); lost != 0) *also += ", " + std::to_string(lost) + " of " + sides[1 - first] + (lost == 1 ? " was left out" : " were left out");
        *also += ".";
      }
    }
  }
  for (uint32_t c = 0; c < (has != EqMode::Stereo ? 2u : 1u); ++c) {
    const std::vector<DeviceId>& from = painted[of[c]];
    if (from.empty()) continue;
    if (now->bands[c].size() + from.size() > kMaxBandsPerChain) return invalid("Hot-Swap: with the painted strokes this EQ would have more than " + std::to_string(kMaxBandsPerChain) + " bands");
    std::vector<DeviceId> order = groupsOf(now->bands[c]);
    std::vector<BandInfo> back;
    for (const DeviceId band : from) {
      const Result<DeviceId> copy = bandAgain(k, p, ids, *eqInfo(k.doc(), eq), band, now->chain[c], true, true);
      if (!copy) return copy.error();
      order.push_back(*copy);
      back.push_back(*bandInfo(k.doc(), *copy));
    }
    PQ_DOC_TRY(releaseSolo(k, back));
    PQ_DOC_TRY(relaySeries(k, ids, now->chain[c], order));
  }
  PQ_DOC_TRY(layListening(k, ids, eq));
  PQ_DOC_TRY(declareInput(k, eq));
  PQ_DOC_TRY(relayPanel(k, eq));
  batchOf(*e).commands = std::move(k.commands);
  return e;
}

namespace {
uint32_t typeOf(const Device& block) { return static_cast<uint32_t>(std::lround(std::clamp(valueBlockUnits(block), 0.0, 7.0))); }
}  // namespace

Result<PresetBlocks> presetBlocks(const Project& p, std::span<const DeviceId> devices) {
  Result<BlockSet> all = copyBlocks(p, devices);
  if (!all) return all.error();
  PresetBlocks out;
  std::vector<DeviceId> marked;
  for (const DevicePtr& d : all->devices)
    if (d->setting(kBandStrokesSetting) != nullptr) marked.push_back(d->id);
  const auto unmark = [](BlockSet& set) {  // VS.46: what is saved is the user's
    for (DevicePtr& d : set.devices)
      if (d->setting(kEqPaintedSetting) != nullptr) {
        auto x = std::make_shared<Device>(*d);
        std::erase_if(x->settings, [](const DeviceValue& v) { return v.name == kEqPaintedSetting; });
        d = std::move(x);
      }
  };
  if (marked.empty()) {
    unmark(*all);
    out.blocks = std::move(*all);
    return out;
  }
  // Taken out of a copy of the document, as the user would delete them: the chains close, the strip is laid out again.
  IdSource ids;
  ids.reserveThrough(maxEntityId(p));
  Steps k(p);
  const Track& track = *findDevice(p, marked.front()).track;
  if (track.frozen) PQ_DOC_TRY(k.add(SetTrackFrozen{track.id, false}));
  for (const DeviceId band : marked) {
    const std::optional<BandInfo> b = bandInfo(k.doc(), band);
    // (VS.42: a drawn High Pass or Low Pass has its strokes in its Frequency.)
    const Device* type = b ? findDevice(k.doc(), b->type).device : nullptr;
    const bool cuts = type != nullptr && bandTypeOpenAt(typeOf(*type)).has_value();
    const Device* gain = b && !cuts ? findDevice(k.doc(), b->gain).device : nullptr;
    const auto plays = [&](const LanePtr& l) { return b && l->param == ParamRef::device(cuts ? b->frequency : b->gain, kValueParam) && !l->points.empty(); };
    const bool strokes = std::any_of(track.lanes.begin(), track.lanes.end(), plays);
    out.strokes = out.strokes || strokes;
    // (edit_eq_brush.h: without its lane and turned up it is the user's. One by itself, in no EQ, stays as a band.)
    const bool own = !strokes && gain != nullptr && std::fabs(valueBlockUnits(*gain)) > 0.01;
    const bool asked = std::find(devices.begin(), devices.end(), band) != devices.end();  // (the band is what is saved: without its strokes)
    if (!own && !asked && eqOfBand(k.doc(), band)) PQ_DOC_TRY(k.add(removeBand(k.doc(), ids, band)));
    else PQ_DOC_TRY(k.add(SetDeviceSetting{band, std::string(kBandStrokesSetting), std::nullopt}));
  }
  Result<BlockSet> rest = copyBlocks(k.doc(), devices);
  if (!rest) return rest.error();
  unmark(*rest);
  out.blocks = std::move(*rest);
  return out;
}

namespace {
// The lane on control `block` of a painted band, and where the band does the most.
struct StrokesLane {
  TrackId track;
  const AutomationLane* lane;
  const Device* block;
  BandRole role;
  double tick;
  bool before;  // a step follows at `tick`: it is what comes before it that does the most (Delete Time leaves such, and the hand)
  uint32_t type;  // VS.42: of a filter without a gain (bandTypeOpenAt) the strokes are its Frequency

  // What the lane says there, `pts` being its points, or those turned.
  double value(const std::vector<Breakpoint>& pts) const noexcept {
    if (before)
      if (const auto at = std::find_if(pts.begin(), pts.end(), [&](const Breakpoint& b) { return static_cast<double>(b.tick) >= tick; });
          at != pts.end() && static_cast<double>(at->tick) == tick)
        return at->value;
    return evalAutomation(std::span<const Breakpoint>(pts), tick);
  }
};
std::optional<StrokesLane> strokesLane(const Project& p, DeviceId block) {
  const DeviceLoc l = findDevice(p, block);
  if (l.device == nullptr || !l.device->group.valid() || l.device->curve(kValueParam) == nullptr) return std::nullopt;
  const BandRole role = bandRole(*l.device);
  if (role != BandRole::Frequency && role != BandRole::Q && role != BandRole::Gain && role != BandRole::Threshold) return std::nullopt;
  const Device* g = findDevice(p, l.device->group).device;
  if (g == nullptr || g->setting(kBandStrokesSetting) == nullptr) return std::nullopt;
  const std::optional<BandInfo> band = bandInfo(p, g->id);
  if (!band) return std::nullopt;
  const auto on = [&](DeviceId knob) -> const AutomationLane* {
    for (const LanePtr& x : l.track->lanes)
      if (x->param == ParamRef::device(knob, kValueParam) && !x->points.empty()) return x.get();
    return nullptr;
  };
  const Device* kind = findDevice(p, band->type).device;
  const uint32_t type = kind != nullptr ? typeOf(*kind) : 4u;
  const std::optional<float> open = bandTypeOpenAt(type);
  const AutomationLane *own = on(block), *gain = on(open ? band->frequency : band->gain);
  if (own == nullptr || gain == nullptr) return std::nullopt;
  const auto away = [&](const Breakpoint& b) { return std::fabs(b.value - open.value_or(0.5f)); };  // (0 dB is the middle)
  const std::vector<Breakpoint>& pts = gain->points;
  size_t most = 0;
  for (size_t i = 1; i < pts.size(); ++i) {
    if (i + 1 < pts.size() && pts[i - 1].tick == pts[i + 1].tick) continue;  // (within a step: nothing of it is heard)
    if (away(pts[i]) > away(pts[most])) most = i;
  }
  if (away(pts[most]) * 48.0 <= 0.01) return std::nullopt;  // (edit_eq_brush.h kBrushLeastDb: no strokes)
  return StrokesLane{l.track->id, own, l.device, role, static_cast<double>(pts[most].tick), most + 1 < pts.size() && pts[most + 1].tick == pts[most].tick, type};
}
}  // namespace

std::optional<double> strokesPosition(const Project& p, DeviceId block) {
  const std::optional<StrokesLane> s = strokesLane(p, block);
  if (!s) return std::nullopt;
  return s->value(s->lane->points);
}

EditResult turnStrokes(const Project& p, DeviceId block, double position) {
  const std::optional<StrokesLane> s = strokesLane(p, block);
  if (!s) return invalid("no painted strokes on this control");
  if (!std::isfinite(position)) return invalid("a position is finite");
  Edit out = makeEdit("Painted Strokes");
  out.devices.push_back(s->block->group);
  const std::vector<Breakpoint>& pts = s->lane->points;
  const dsp::Curve& c = *s->block->curve(kValueParam);
  const auto units = [&](double at) { return dsp::evalCurveUnits(c, std::clamp(at, 0.0, 1.0)); };
  // (Where a filter without a gain is open there is no stroke: that stays, and is none of its frequencies.)
  const bool cuts = s->role == BandRole::Frequency && bandTypeOpenAt(s->type).has_value();
  const auto open = [&](const Breakpoint& b) { return cuts && bandOpen(s->type, b.value); };
  double was = s->value(pts), lo = std::numeric_limits<double>::infinity(), hi = -lo;
  for (const Breakpoint& b : pts)
    if (!open(b)) lo = std::min(lo, units(b.value)), hi = std::max(hi, units(b.value));
  const double from = units(was);
  double to = units(position), by = 1.0;
  const bool same = std::fabs(position - was) < 1e-6;  // (a drag back to where it began: exactly as it was)
  if (s->role == BandRole::Threshold) {
    by = same ? 0.0 : std::clamp(to - from, units(0.0) - lo, units(1.0) - hi);
  } else if (s->role == BandRole::Gain) {
    if (std::fabs(to) < kStrokesLeastDb) to = std::copysign(kStrokesLeastDb, to != 0.0 ? to : from);
    by = same ? 1.0 : to / from;  // (its largest is `from`: the others stay inside too)
  }
  // (a lane that goes beyond what can be heard already may stay there)
  const bool factor = (s->role == BandRole::Frequency || s->role == BandRole::Q) && from > 0.0 && lo > 0.0;
  const double least = !factor ? 1.0 : (s->role == BandRole::Frequency ? std::min(20.0, lo) : units(0.0)) / lo;
  const double most = !factor ? 1.0 : (s->role == BandRole::Frequency ? std::max(cuts ? kPathHighHz : 20000.0, hi) : units(1.0)) / hi;
  if (factor && !same) by = std::clamp(to / from, least, most);
  UpdateBreakpoints turned{s->track, s->lane->id, {}};
  turned.points.reserve(pts.size());
  for (int pass = 0; pass < 3; ++pass) {
    turned.points.clear();
    for (const Breakpoint& b : pts) {
      if ((s->role == BandRole::Gain && b.value == 0.5f) || open(b)) continue;  // (0 dB stays)
      turned.points.push_back(b);
      if (same) continue;
      const double v = units(b.value), x = s->role == BandRole::Threshold ? v + by : v * by;
      turned.points.back().value = static_cast<float>(std::clamp(dsp::curvePosition(c, dsp::curveOutput(c, x), b.value), 0.0, 1.0));
    }
    if (!factor || same) break;
    // Between two points a lane goes along the knob's travel, which is no pure logarithm: a factor of both is not quite one in between.
    const double got = units(s->value(turned.points)), next = std::clamp(by * to / got, least, most);
    if (std::fabs(next / by - 1.0) < 1e-6) break;
    by = next;
  }
  batchOf(out).commands.push_back(std::move(turned));
  return out;
}

EditResult setBandType(const Project& p, DeviceId band, uint32_t type) {
  const std::optional<BandInfo> b = bandInfo(p, band);
  if (!b || !b->type.valid()) return invalid("not a band with a Type");
  if (type > 7) return invalid("a band's type is 0 … 7");
  Edit out = makeEdit("Band Type");
  Steps k(p);
  PQ_DOC_TRY(setUnits(k, b->type, static_cast<double>(type)));
  if (b->dynamic.valid()) PQ_DOC_TRY(showDynamics(k, band));  // (VS.11: a type without a gain is static)
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult setBandStages(const Project& p, DeviceId band, uint32_t stages) {
  const std::optional<BandInfo> b = bandInfo(p, band);
  if (!b || !b->stages.valid()) return invalid("not a band with Stages");
  if (stages < 1 || stages > 64) return invalid("a band has 1 … 64 stages");
  if (b->isDynamic && stages > 1) return invalid(std::string(kBandOneStage));
  Edit out = makeEdit("Band Stages");
  Steps k(p);
  PQ_DOC_TRY(setUnits(k, b->stages, static_cast<double>(stages)));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult setEqMode(const Project& p, IdSource& ids, DeviceId eq, EqMode mode) {
  const std::optional<EqInfo> e = eqInfo(p, eq);
  if (!e || !e->mode.valid()) return invalid("not an EQ");
  Edit out = makeEdit("EQ Mode");
  Steps k(p);
  PQ_DOC_TRY(setUnits(k, e->mode, static_cast<double>(mode)));
  if (mode != EqMode::Stereo && e->bands[1].empty() && !e->bands[0].empty()) {
    // The first split: chain B starts as a copy of chain A, with its automation (what the brush drew too) and what its bands hear.
    std::vector<DeviceId> copies;
    for (const BandInfo& b : e->bands[0]) {
      const Result<DeviceId> copy = bandAgain(k, k.doc(), ids, *e, b.group, e->chain[1], true, false);
      if (!copy) return copy.error();
      copies.push_back(*copy);
      out.devices.push_back(*copy);
    }
    PQ_DOC_TRY(relaySeries(k, ids, e->chain[1], copies));
    PQ_DOC_TRY(relayPanel(k, eq));
  }
  PQ_DOC_TRY(layListening(k, ids, eq));
  PQ_DOC_TRY(declareInput(k, eq));
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult setBandDynamic(const Project& p, IdSource& ids, DeviceId band, bool on, std::optional<double> thresholdDb) {
  std::optional<BandInfo> b = bandInfo(p, band);
  if (!b) return invalid("not a band");
  if (thresholdDb && !std::isfinite(*thresholdDb)) return invalid("a threshold is finite");
  Edit out = makeEdit(on ? "Dynamic Band" : "Static Band");
  Steps k(p);
  if (on && !b->dynamic.valid()) {
    // Its filter: what drives its Out, one cable from a block inside it.
    const Wire* last = nullptr;
    uint32_t n = 0;
    for (const Wire& w : wiresOf(p))
      if (!w.toMixer() && w.to == band && w.param == kGroupOutPort) last = &w, ++n;
    if (n != 1 || last->fromNoteSource() || last->from == band || !b->q.valid() || !b->gain.valid() || !b->type.valid())
      return invalid("This band was rebuilt inside: it can't be made dynamic.");
    const Device* type = findDevice(p, b->type).device;
    if (!bandTypeHasGain(typeOf(*type)))
      return invalid("Only a Bell, a Low Shelf or a High Shelf can be dynamic.");
    const BlockSet set = bandDynamicsBlocks(ids, *b, last->from, last->port);
    PQ_DOC_TRY(k.add(RemoveWire{last->id}));
    PQ_DOC_TRY(k.addBlocks(findDevice(p, band).track->id, set));
    for (const DevicePtr& d : set.devices) out.devices.push_back(d->id);
    b = bandInfo(k.doc(), band);
  } else if (b->dynamic.valid()) {
    PQ_DOC_TRY(setUnits(k, b->dynamic, on ? 1.0 : 0.0));
  }
  if (thresholdDb && b->threshold.valid()) PQ_DOC_TRY(setUnits(k, b->threshold, std::clamp(*thresholdDb, kBandThresholdMinDb, 0.0)));
  if (!k.commands.empty()) {
    if (const std::optional<std::pair<EqInfo, uint32_t>> at = eqOfBand(k.doc(), band)) PQ_DOC_TRY(layListening(k, ids, at->first.group));
    PQ_DOC_TRY(showDynamics(k, band));
  }
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult setBandBypass(const Project& p, DeviceId band, bool bypass) {
  const Device* d = findDevice(p, band).device;
  if (d == nullptr || !bandInfo(p, band)) return invalid("not a band");
  Edit out = makeEdit(bypass ? "Bypass Band" : "Enable Band");
  if (d->setting(kSoloRestoreSetting) != nullptr) {  // held off by a solo: what the unsolo restores
    batchOf(out).commands.push_back(SetDeviceSetting{band, std::string(kSoloRestoreSetting), bypass ? 0.0 : 1.0});
    return out;
  }
  if (d->active == !bypass) return out;
  batchOf(out).commands.push_back(SetDeviceActive{band, !bypass});
  return out;
}

EditResult setBandSolo(const Project& p, DeviceId band, bool solo) {
  Result<std::pair<EqInfo, uint32_t>> at = bandAt(p, band);
  if (!at) return std::move(at).error();
  const auto& [e, c] = *at;
  Edit out = makeEdit(solo ? "Solo Band" : "Unsolo Band");
  if (soloed(p, band) == solo) return out;
  Steps k(p);
  if (!solo) {
    PQ_DOC_TRY(releaseSolo(k, e.bands[c]));
  } else {
    PQ_DOC_TRY(releaseSolo(k, e.bands[c]));  // (another band's solo first)
    for (const BandInfo& b : e.bands[c]) {
      const Device* d = findDevice(k.doc(), b.group).device;
      PQ_DOC_TRY(k.add(SetDeviceSetting{b.group, std::string(kSoloRestoreSetting), d->active ? 1.0 : 0.0}));
      const bool on = b.group == band;
      if (d->active != on) PQ_DOC_TRY(k.add(SetDeviceActive{b.group, on}));
    }
    PQ_DOC_TRY(k.add(SetDeviceSetting{band, std::string(kBandSoloSetting), 1.0}));
  }
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace pq::doc::ops
