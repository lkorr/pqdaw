// FD.2: the estimated width of every wire (pq/document/lanes.h).
#include "pq/document/lanes.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>

#include "pq/document/devices.h"
#include "pq/document/main_path.h"
#include "pq/document/model.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/plugin_devices.h"
#include "pq/graph/infer.h"
#include "pq/meta/registry.h"
#include "pq/meta/type.h"

namespace pq::doc {

uint16_t LaneWidths::of(WireId w) const noexcept {
  const auto it = std::lower_bound(wide.begin(), wide.end(), w, [](const auto& a, WireId b) { return a.first < b; });
  return it != wide.end() && it->first == w ? it->second : uint16_t{0};
}
uint16_t LaneWidths::onOf(DeviceId module) const noexcept {
  const auto it = std::lower_bound(on.begin(), on.end(), module, [](const auto& a, DeviceId b) { return a.first < b; });
  return it != on.end() && it->first == module ? it->second : uint16_t{0};
}
LaneShape LaneWidths::shapeOf(WireId w) const noexcept {
  const uint16_t width = of(w);
  if (width == 0) return {};
  return LaneShape::ofWidth(width, std::binary_search(stereoWires.begin(), stereoWires.end(), w));
}
LaneShape LaneWidths::onShape(DeviceId module) const noexcept {
  const uint16_t n = onOf(module);
  if (n == 0) return {};
  return {n, std::binary_search(stereoOn.begin(), stereoOn.end(), module)};
}
bool laneStereoOf(const Device& d) noexcept {
  const DeviceValue* v = d.setting(kLaneStereoSetting);
  return v != nullptr && v->value >= 0.5;
}
uint32_t laneMaskOff(const Device& d) noexcept {
  const DeviceValue* v = d.setting(kLaneMaskSetting);
  return v != nullptr && v->value >= 1.0 && v->value <= 4294967295.0 ? static_cast<uint32_t>(v->value) : 0u;
}
uint16_t LaneWidths::replicatedOf(DeviceId group) const noexcept {
  const auto it = std::lower_bound(replicated.begin(), replicated.end(), group, [](const auto& a, DeviceId b) { return a.first < b; });
  return it != replicated.end() && it->first == group ? it->second : uint16_t{0};
}
uint16_t LaneWidths::fanOf(WireId w) const noexcept {
  const auto it = std::lower_bound(fanned.begin(), fanned.end(), w, [](const auto& a, WireId b) { return a.first < b; });
  return it != fanned.end() && it->first == w ? it->second : uint16_t{0};
}
uint16_t LaneWidths::mergeOf(WireId w) const noexcept {
  const auto it = std::lower_bound(merged.begin(), merged.end(), w, [](const auto& a, WireId b) { return a.first < b; });
  return it != merged.end() && it->first == w ? it->second : uint16_t{0};
}
uint16_t LaneWidths::widenOf(DeviceId group) const noexcept {
  const auto it = std::lower_bound(widened.begin(), widened.end(), group, [](const auto& a, DeviceId b) { return a.first < b; });
  return it != widened.end() && it->first == group ? it->second : uint16_t{0};
}
uint16_t LaneWidths::narrowOf(DeviceId group) const noexcept {
  const auto it = std::lower_bound(narrowed.begin(), narrowed.end(), group, [](const auto& a, DeviceId b) { return a.first < b; });
  return it != narrowed.end() && it->first == group ? it->second : uint16_t{0};
}
uint16_t LaneWidths::boundOf(DeviceId group) const noexcept {
  const auto it = std::lower_bound(bound.begin(), bound.end(), group, [](const auto& a, DeviceId b) { return a.first < b; });
  return it != bound.end() && it->first == group ? it->second : uint16_t{0};
}

namespace {

// A width as the compiler writes it at the start of `s` ("mono", "stereo", "ch(8)"): its channel count and how many
// characters it took; 0: none.
uint32_t parseWidth(std::string_view s, size_t& used) {
  if (s.starts_with("mono")) return used = 4, 1u;
  if (s.starts_with("stereo")) return used = 6, 2u;
  if (!s.starts_with("ch(")) return 0;
  uint32_t n = 0;
  size_t i = 3;
  for (; i < s.size() && s[i] >= '0' && s[i] <= '9'; ++i) n = n * 10 + static_cast<uint32_t>(s[i] - '0');
  if (i == 3 || i >= s.size() || s[i] != ')') return 0;
  used = i + 1;
  return n;
}
// The lanes of `w` channels, counted by their kind: "8 lanes", "4 stereo lanes", "1 lane".
std::string lanesText(uint32_t w, bool stereoLanes) {
  const LaneShape s = LaneShape::ofWidth(w, stereoLanes);
  return std::to_string(s.lanes) + (s.stereo ? " stereo lane" : " lane") + (s.lanes == 1 ? "" : "s");
}
// "8 lanes", "a stereo signal", "a mono signal".
std::string cableText(uint32_t w, bool stereoLanes = false) {
  return w == 1 ? "a mono signal" : w == 2 ? "a stereo signal" : lanesText(w, stereoLanes);
}

}  // namespace

LaneRefusalCable laneRefusalCable(const Project& p, const LaneWidths& widths, WireId w) {
  LaneRefusalCable c;
  c.stereoLanes = widths.shapeOf(w).stereo;
  const Wire* x = findWire(p, w);
  if (x == nullptr || x->toMixer() || !x->to.valid()) return c;
  const Device* to = findDevice(p, x->to).device;
  if (to == nullptr || !isGroupDevice(*to) || x->param == kGroupOutPort) return c;
  if (to->setting(kLaneCountSetting) != nullptr && widths.boundOf(to->id) != 0) {
    c.laneModule = true;
    c.stereoLanes = c.stereoLanes || laneStereoOf(*to);
  }
  return c;
}

std::string laneRefusal(std::string_view message, LaneRefusalCable cable) {
  constexpr std::string_view kHead = "width mismatch: ";
  const size_t at = message.find(kHead);
  if (at == std::string_view::npos) return {};
  std::string_view s = message.substr(at + kHead.size());
  size_t used = 0;
  const uint32_t a = parseWidth(s, used);
  if (a == 0) return {};
  s.remove_prefix(used);
  const bool into = s.starts_with(" into "), meet = s.starts_with(" and ");
  if (!into && !meet) return {};
  s.remove_prefix(into ? 6 : 5);
  const uint32_t b = parseWidth(s, used);
  if (b == 0 || (a <= 2 && b <= 2)) return {};  // (mono / stereo only: the compiler's own words)
  const bool st = cable.stereoLanes;
  if (meet) {
    return cableText(std::max(a, b), st) + " and " + cableText(std::min(a, b), st) +
           " meet here: only a mono signal joins a lane cable (fan the other out with Lanes, or merge the lanes first)";
  }
  const std::string head = a > 2 ? cableText(a, st) : std::string(a == 2 ? "A stereo signal" : "A mono signal");
  if (!cable.laneModule && b == 2) return head + " into a stereo input: merge the lanes first (a Merge module)";
  if (!cable.laneModule && b == 1) return head + " into a mono input: take one of them first (" + (st ? "a channel block)" : "an Unpack module)");
  const LaneShape set = LaneShape::ofWidth(b, st), had = LaneShape::ofWidth(a, st);
  return head + " into a module set to " + lanesText(b, st) + ": " +
         (a > 2 ? "set its lane count to " + std::to_string(had.lanes)
                : set.stereo ? std::string("add a Lanes module set to Stereo before it and a Merge after it")
                             : std::string("add a Lanes module before it and a Merge after it (its menu: Wrap in Lanes / Merge), or set its lane count to 2"));
}

std::string laneCountRefusal(std::string_view message, uint32_t cable, bool stereoLanes) {
  constexpr std::string_view kHead = "width mismatch: ";
  const size_t at = message.find(kHead);
  if (at == std::string_view::npos || cable <= 2) return {};
  std::string_view s = message.substr(at + kHead.size());
  size_t used = 0;
  const uint32_t a = parseWidth(s, used);
  if (a == 0) return {};
  s.remove_prefix(used);
  if (!s.starts_with(" and ")) return {};
  s.remove_prefix(5);
  const uint32_t b = parseWidth(s, used);
  if (b == 0 || (a != cable && b != cable) || a == b) return {};
  const uint32_t other = a == cable ? b : a;
  return lanesText(cable, stereoLanes) + " into a module that runs " + (other > 2 ? lanesText(other, stereoLanes) : std::string("a stereo signal")) +
         ": give both the same lane count (the N chip)";
}

// ---- FD.10: lane tabs ---------------------------------------------------------------------------------------------

std::string laneParamName(std::string_view param, uint32_t lane) {
  std::string s(param);
  s += kLaneParamSeparator;
  s += std::to_string(lane);
  return s;
}

bool parseLaneParam(std::string_view name, std::string_view& base, uint32_t& lane) noexcept {
  const size_t at = name.rfind(kLaneParamSeparator);
  if (at == std::string_view::npos || at == 0) return false;
  const std::string_view digits = name.substr(at + kLaneParamSeparator.size());
  if (digits.empty() || digits.size() > 2 || (digits.size() == 2 && digits[0] == '0')) return false;
  uint32_t v = 0;
  for (const char c : digits) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + static_cast<uint32_t>(c - '0');
  }
  if (v >= kMaxLaneTabs) return false;
  base = name.substr(0, at);
  lane = v;
  return true;
}

namespace {
constexpr std::string_view kSpreadSuffix[] = {"__sp_lo", "__sp_hi", "__sp_shape", "__sp_seed"};  // LaneSpreadPart order
}  // namespace

std::string laneSpreadParamName(std::string_view param, LaneSpreadPart part) {
  std::string s(param);
  s += kSpreadSuffix[static_cast<size_t>(part)];
  return s;
}

std::string laneSpreadFractionName(std::string_view param, uint32_t lane) {
  std::string s(param);
  s += "__sp_t";
  s += std::to_string(lane);
  return s;
}

bool parseLaneSpreadParam(std::string_view name, std::string_view& base, LaneSpreadPart& part) noexcept {
  for (size_t i = 0; i < std::size(kSpreadSuffix); ++i)
    if (name.size() > kSpreadSuffix[i].size() && name.ends_with(kSpreadSuffix[i])) {
      base = name.substr(0, name.size() - kSpreadSuffix[i].size());
      part = static_cast<LaneSpreadPart>(i);
      return true;
    }
  return false;
}

std::string_view laneParamBase(std::string_view name) noexcept {
  std::string_view base;
  uint32_t lane = 0;
  LaneSpreadPart part{};
  if (parseLaneParam(name, base, lane) || parseLaneSpreadParam(name, base, part)) return base;
  return name;
}

namespace {
const DeviceValue* valueOf(std::span<const DeviceValue> values, std::string_view name) noexcept {
  const auto it = std::lower_bound(values.begin(), values.end(), name, [](const DeviceValue& v, std::string_view n) { return v.name < n; });
  return it != values.end() && it->name == name ? &*it : nullptr;
}
}  // namespace

double laneOffset(std::span<const DeviceValue> values, std::string_view base, uint32_t lane) {
  if (lane >= kMaxLaneTabs) return 0.0;
  const DeviceValue* v = valueOf(values, laneParamName(base, lane));
  return v != nullptr ? v->value : 0.0;
}
double laneOffset(const Device& d, uint32_t lane) { return laneOffset(d.params, kValueParam, lane); }

double LaneSpread::at(uint32_t lane, uint32_t lanes) const noexcept {
  if (!on) return 0.0;
  return lo + (hi - lo) * static_cast<double>(spreadFraction(shape, lanes, seed, lane));
}

LaneSpread laneSpread(std::span<const DeviceValue> values, std::string_view base) noexcept {
  LaneSpread s;
  for (const DeviceValue& v : values) {  // (sorted by name: the four sit together; a scan is as cheap)
    std::string_view b;
    LaneSpreadPart part{};
    if (!parseLaneSpreadParam(v.name, b, part) || b != base) continue;
    switch (part) {
      case LaneSpreadPart::Lo: s.on = true, s.lo = v.value; break;
      case LaneSpreadPart::Hi: s.on = true, s.hi = v.value; break;
      case LaneSpreadPart::Shape: s.shape = static_cast<SpreadShape>(std::clamp(static_cast<int>(v.value), 0, 2)); break;
      case LaneSpreadPart::Seed: s.seed = static_cast<uint32_t>(std::max(0.0, v.value)); break;
    }
  }
  return s;
}
LaneSpread laneSpread(const Device& d) noexcept { return laneSpread(d.params, kValueParam); }

double lanePosition(std::span<const DeviceValue> values, std::string_view base, uint32_t lane, double all, uint32_t lanes) {
  return std::clamp(all + laneSpread(values, base).at(lane, lanes) + laneOffset(values, base, lane), 0.0, 1.0);
}
double lanePosition(const Device& d, uint32_t lane, double all, uint32_t lanes) {
  return lanePosition(d.params, kValueParam, lane, all, lanes);
}

uint32_t laneOffsetMask(std::span<const DeviceValue> values, std::string_view base) noexcept {
  uint32_t m = 0;
  for (const DeviceValue& v : values) {
    std::string_view b;
    uint32_t lane = 0;
    if (parseLaneParam(v.name, b, lane) && (base.empty() || b == base)) m |= uint32_t{1} << lane;
  }
  return m;
}
uint32_t laneOffsetMask(const Device& d) noexcept { return laneOffsetMask(d.params); }

LaneTabsOwner laneTabsOwner(const LaneWidths& widths, const std::vector<DevicePtr>& list, const Device& d) {
  if (widths.on.empty()) return {};
  const Device* at = &d;
  for (uint32_t depth = 0; at != nullptr && depth <= kMaxGroupDepth; ++depth) {
    if (const LaneShape s = widths.onShape(at->id); s.lanes != 0) return {at->id, s.lanes, s.stereo};
    if (!at->group.valid()) return {};
    const DeviceId g = at->group;
    at = nullptr;
    for (const DevicePtr& x : list)
      if (x->id == g) {
        at = x.get();
        break;
      }
  }
  return {};
}

uint16_t laneTabsWidth(const LaneWidths& widths, const std::vector<DevicePtr>& list, const Device& d) {
  return laneTabsOwner(widths, list, d).lanes;
}

std::vector<const Device*> laneTabBlocks(const Project& p, DeviceId module) {
  const DeviceLoc l = findDevice(p, module);
  if (l.device == nullptr) return {};
  if (isValueDevice(*l.device)) return {l.device};
  std::vector<const Device*> out;
  if (!isGroupDevice(*l.device)) return out;
  for (const Device* d : groupMembersDeep(l.list(), module))
    if (isValueDevice(*d)) out.push_back(d);
  return out;
}

uint32_t moduleLaneOffsets(const Project& p, DeviceId module) {
  uint32_t m = 0;
  for (const Device* d : laneTabBlocks(p, module)) m |= laneOffsetMask(*d);
  for (const Device* d : laneDataEngines(p, module)) m |= metaLaneMask(*d->metaAt(""));  // SL.5
  return m;
}

bool moduleHasSpread(const Project& p, DeviceId module) {
  for (const Device* d : laneTabBlocks(p, module))
    if (laneSpread(*d).on) return true;
  for (const Device* d : laneDataEngines(p, module))  // SL.5
    if (metaHasSpread(*d->metaAt(""))) return true;
  return false;
}

// ---- SL.5: lane data --------------------------------------------------------------------------------------------------

namespace {
// `rec` (a record) with field `name` set to number `v`.
void setNumber(meta::DataValue& rec, std::string_view name, double v) {
  for (auto& [k, f] : rec.fields)
    if (k == name) {
      f = meta::DataValue::num(v);
      return;
    }
  const auto at = std::lower_bound(rec.fields.begin(), rec.fields.end(), name, [](const auto& f, std::string_view n) { return f.first < n; });
  rec.fields.emplace(at, std::string(name), meta::DataValue::num(v));
}
double numberOr(const meta::DataValue* rec, std::string_view name, double def) noexcept {
  const meta::DataValue* f = rec != nullptr && rec->kind == meta::DataValue::Kind::Record ? rec->field(name) : nullptr;
  return f != nullptr && f->kind == meta::DataValue::Kind::Number ? f->number : def;
}
}  // namespace

meta::DataPtr metaLaneData(const meta::Type& t, const MetaInstance* inst, uint32_t lane, uint32_t lanes) {
  const bool own = inst != nullptr && inst->type == t.id;
  meta::DataPtr all = own && inst->data != nullptr ? inst->data : t.defaultData != nullptr ? t.defaultData() : nullptr;
  if (!own || !inst->hasLanes() || lanes == 0 || lane >= lanes || lane >= kMaxLaneTabs) return all;
  const meta::DataValue* record = inst->laneRecord(lane);
  std::optional<meta::DataValue> out;
  if (record != nullptr && record->kind == meta::DataValue::Kind::Record) out = *record;
  for (const meta::DataFieldSpec& f : t.dataFields) {
    const double offset = laneOffset(inst->laneValues, f.name, lane);
    const LaneSpread spread = laneSpread(inst->laneValues, f.name);
    const double allValue = numberOr(all.get(), f.name, f.def);
    if (offset == 0.0 && !spread.on) {
      if (out) setNumber(*out, f.name, allValue);  // (an own record's knobs are All's)
      continue;
    }
    const dsp::Curve curve = meta::dataFieldCurve(f);
    const double pos = std::clamp(dsp::curvePosition(curve, allValue, 0.0) + spread.at(lane, lanes) + offset, 0.0, 1.0);
    double v = dsp::evalCurve(curve, pos);
    if (f.steps >= 2 && f.max != f.min) {  // a stepped knob: its nearest step
      const double step = (f.max - f.min) / static_cast<double>(f.steps - 1);
      v = f.min + std::round((v - f.min) / step) * step;
    }
    if (!out) out = all != nullptr && all->kind == meta::DataValue::Kind::Record ? *all : meta::DataValue::record({});
    setNumber(*out, f.name, v);
  }
  if (!out) return all;
  return std::make_shared<const meta::DataValue>(std::move(*out));
}

std::vector<const Device*> laneDataEngines(const Project& p, DeviceId module) {
  std::vector<const Device*> out;
  const DeviceLoc l = findDevice(p, module);
  if (l.device == nullptr) return out;
  auto has = [](const Device& d) {
    const MetaInstance* m = isMetaDevice(d) ? d.metaAt("") : nullptr;
    return m != nullptr && m->hasLanes();
  };
  if (has(*l.device)) out.push_back(l.device);
  if (!isGroupDevice(*l.device)) return out;
  for (const Device* d : groupMembersDeep(l.list(), module))
    if (has(*d)) out.push_back(d);
  return out;
}

uint32_t metaLaneMask(const MetaInstance& inst) noexcept {
  uint32_t m = laneOffsetMask(inst.laneValues);
  for (const MetaLaneData& x : inst.laneData)
    if (x.lane < kMaxLaneTabs) m |= uint32_t{1} << x.lane;
  return m;
}

LaneSpread controlSpread(const Device& d, std::string_view field) noexcept {
  if (field.empty()) return laneSpread(d);
  const MetaInstance* m = d.metaAt("");
  return m != nullptr ? laneSpread(m->laneValues, field) : LaneSpread{};
}

bool metaHasSpread(const MetaInstance& inst) noexcept {
  for (const DeviceValue& v : inst.laneValues) {
    std::string_view base;
    LaneSpreadPart part{};
    if (parseLaneSpreadParam(v.name, base, part) && (part == LaneSpreadPart::Lo || part == LaneSpreadPart::Hi)) return true;
  }
  return false;
}

std::vector<WireId> laneBlameOuter(const Project& p, const LaneWidths& widths, WireId inner) {
  std::vector<WireId> found;
  const uint16_t width = widths.of(inner);
  const Wire* x = findWire(p, inner);
  if (width == 0 || x == nullptr || x->fromNoteSource() || x->fromMixerOut() || !x->from.valid() || !x->to.valid()) return found;
  const DeviceLoc from = findDevice(p, x->from), to = findDevice(p, x->to);
  if (from.device == nullptr || to.device == nullptr || from.track != to.track) return found;
  const std::vector<DevicePtr>& devices = from.track->devices;
  auto parentOf = [&](DeviceId d) {
    for (const DevicePtr& q : devices)
      if (q->id == d) return q->group;
    return DeviceId{};
  };
  // The innermost group holding both ends: a wire out of a group's In terminal or into its Out terminal is inside it.
  auto homeOf = [&](DeviceId d, bool terminal) { return terminal ? d : parentOf(d); };
  const DeviceId a = homeOf(x->from, isGroupDevice(*from.device) && x->port == kGroupInPort);
  const DeviceId b = homeOf(x->to, isGroupDevice(*to.device) && x->param == kGroupOutPort);
  DeviceId group;
  for (DeviceId g = a; g.valid() && !group.valid(); g = parentOf(g))
    for (DeviceId h = b; h.valid(); h = parentOf(h))
      if (g == h) {
        group = g;
        break;
      }
  if (!group.valid()) return found;
  auto inside = [&](DeviceId d) { return d.valid() && d != group && groupContains(devices, group, d); };
  // Back along the cables of that width.
  const WireList& wires = wiresOf(p);
  std::vector<DeviceId> todo, seen;
  auto push = [&](DeviceId d) {
    if (std::find(seen.begin(), seen.end(), d) != seen.end()) return;
    seen.push_back(d);
    todo.push_back(d);
  };
  auto crossing = [&](const Wire& w) {
    if (std::find(found.begin(), found.end(), w.id) == found.end()) found.push_back(w.id);
  };
  // Through the group's In terminal: the cables into its main input.
  auto throughIn = [&] {
    for (const Wire& o : wires)
      if (o.to == group && o.param != kGroupOutPort && widths.of(o.id) == width) crossing(o);
  };
  if (x->from == group && x->port == kGroupInPort) throughIn();
  else push(x->from);
  constexpr size_t kDepth = 256;
  for (size_t at = 0; at < todo.size() && at < kDepth; ++at) {
    const DeviceId d = todo[at];
    for (const Wire& w : wires) {
      if (w.to != d || w.id == inner || widths.of(w.id) != width) continue;
      if (w.fromNoteSource() || w.fromMixerOut() || !w.from.valid()) continue;
      if (w.from == group && w.port == kGroupInPort) throughIn();
      else if (w.from != group && !inside(w.from)) crossing(w);
      else if (w.from != group) push(w.from);
    }
  }
  std::sort(found.begin(), found.end());
  return found;
}

namespace {

enum class Rule : uint8_t { Join, Pack, Group, Fixed };

struct Dev {
  Rule rule = Rule::Join;
  bool active = true;
  // What a cable out of a group's In terminal finds here: a `channel` block (its index + 1), a native engine with a
  // declared output width (kEngine), anything else (0: it takes any width).
  static constexpr uint16_t kEngine = 0xFFFF;
  uint16_t takes = 0;
  bool analyser = false;  // BR25.A3: it passes its input on and shows it (meta::Type::analyser)
  DeviceId id;
  bool control = false;  // a value block: the wires into it drive its control (lower.h "Lane cables": the rule below)
  bool atom = false;     // an atom block that joins what reaches it (FD.5: a lane mask applies)
  bool stereoIn = false; // a group declaring its input a stereo pair (kStereoInputSetting)
  bool monoLanes = false;  // VS.11: … or mono lanes each by itself (kPairOrMonoLanes)
  bool both = false;       // a value block that takes both channels of a stereo cable (model.h kValueStereoSetting)
  bool whole = false;      // VS.11: a `channel` block that passes mono lanes on (kChannelWholeSetting)
  uint32_t track = 0;    // its track's id
  uint16_t in = 1, out = 1;  // Group: what reaches its main input / its Out terminal; the others: `out`
  uint16_t inRaw = 1;        // BR.Z2: Group: the widest cable into its main input (`in`: that, or what a stereo one is fanned to)
  uint32_t firstWire = 0, wireCount = 0;  // into `into`: the wires into it
  // SL.1 (lanes.h "STEREO LANES"): the kind of the lane cable here — kNoKind: none / not known, kMonoLanes,
  // kStereoLanes. `module`: a group with an N (kLaneCountSetting) and its own kind (`moduleStereo`); `laneIn`: its main
  // input takes its lanes (Merge, Unpack, Matrix). `parent`: the group holding it (devs index).
  bool module = false, moduleStereo = false, laneIn = false;
  bool oneLane = false;  // BR22.E: `laneIn` with one mono lane: its main input takes 1 channel
  uint32_t parent = graph::kNone;
  uint8_t kindIn = 0, kindOut = 0;
  // SL.3 (lanes.h "REPLICATED GROUPS"): `pair` — a `channel` block reads its In terminal directly; `fixed` — it cannot be
  // run once per lane (a hosted plugin inside it); `rep` — it runs once per stereo lane (found by the rounds below: its
  // output is then as wide as its input); `replica` — the lowering's own copy of such a group (kLaneReplicaSetting).
  bool pair = false, fixed = false, rep = false, replica = false;
  uint16_t out0 = 1;  // `out` before any wire is looked at (a fixed block's width)
  // BR25.A2 (lanes.h "REPLICATED GROUPS"): N when the group runs once per lane for the lanes on its CONTROLS (found by the
  // rounds below), and N of the lowering's own copy (`replica`): its main input and its output are N stereo lanes.
  uint16_t perLane = 0;
  // BR25.A2 (lower.h "Group Mix"): of a group its Mix block (devs index, switched on): dry + Mix * (wet - dry) is what leaves it.
  uint32_t mix = graph::kNone;
  bool isMix = false;
  // BR25.A (lanes.h "MERGED cables"): a group whose main input is a left / right pair and that does not run per lane:
  // the lanes of each cable into it are merged before it.
  bool merges = false;
  // A block (no group) that is switched off passes what reaches its main input, at any width: that input's name.
  bool passes = false;
  std::string passIn;
  const Device* device = nullptr;
};
constexpr uint8_t kNoKind = 0, kMonoLanes = 1, kStereoLanes = 2;

// The main input of block `d` by its patch's name (a cable into it names it so, or kMainPort).
std::string mainInputName(const Device& d) {
  if (isMetaDevice(d) || isPluginDevice(d)) return mainPortsOf(d, nullptr).in;
  if (const graph::Patch* patch = builtinBlockPatch(d))
    for (graph::NodeIndex v = 0; v < patch->nodeCount(); ++v)
      if (patch->node(v).kind == graph::NodeKind::Input && patch->outputType(v, 0).rate != graph::Rate::Const) return patch->nodeName(v);
  return {};
}
// CP.8 (lanes.h "SWITCHED-OFF BLOCKS"): the cables a switched-off block has in the lowered graph; every other one of its
// cables carries nothing.
struct OffBlock {
  uint32_t dev = graph::kNone;
  bool gone = false;    // none: inside a switched-off group (left out with it), or its main input takes no signal of the shape
                        // its main output gives (main_path.h mainInputPasses: an oscillator)
  bool onPath = false;  // on its track's main path: passed by along the path, `in` → `out`
  WireId in, out;
  std::string inPort, outPort;  // any other: its main input passes to its main output (the ports' own names)
  bool takes(const Wire& w) const noexcept {
    if (gone || onPath) return !gone && w.id == in;
    // (TX.patching: a cable that adds to a param goes into its `<param>_add` input)
    return w.param == kMainPort || w.param == inPort ||
           (inPort.size() == w.param.size() + 4 && inPort.starts_with(w.param) && inPort.ends_with("_add"));
  }
  bool gives(const Wire& w) const noexcept {
    if (gone || onPath) return !gone && w.id == out;
    return w.port == kMainPort || w.port == outPort;
  }
};
// What switched-off block `d` passes when it is neither on a main path nor inside a switched-off group.
OffBlock offBlockOf(const Project& p, const Device& d, const GroupIns* ins) {
  OffBlock o;
  const bool named = isGroupDevice(d) || isMetaDevice(d) || isPluginDevice(d);
  const graph::Patch* patch = named ? nullptr : builtinBlockPatch(d);
  if (named) {
    const MainPorts m = mainPortsOf(d, nullptr);
    o.inPort = m.in, o.outPort = m.out;
  } else if (patch != nullptr) {
    o.inPort = mainInputName(d);
    for (graph::NodeIndex v = 0; v < patch->nodeCount() && o.outPort.empty(); ++v)
      if (patch->node(v).kind == graph::NodeKind::Output) o.outPort = patch->nodeName(v);
  }
  o.gone = !isPluginDevice(d) && (named || patch != nullptr) && !mainInputPasses(p, d, patch, ins);
  return o;
}
// Whether `param` of a block of fixed width (a native engine, a plugin, a Send node) is a signal input, not a control.
bool signalInputOf(const Device& d, std::string_view param) {
  if (param == kMainPort) return true;
  if (isMetaDevice(d)) {
    const meta::Type* type = meta::findType(metaDeviceType(d));
    return type != nullptr && type->inputIndex(param) >= 0;
  }
  return isPluginDevice(d) ? param == "x" || param == "sc" : param == mainInputName(d);
}

// The widths (laneWidths) and, with `ahead`, the lane count a signal into `aheadTo`.`aheadParam` meets (laneWidthAhead).
// FD.9: with `all`, every wire's estimated width (wiresOf order; also without any pack block).
LaneWidths solve(const Project& p, DeviceId aheadTo, std::string_view aheadParam, LaneShape* ahead, std::vector<uint16_t>* all = nullptr,
                 bool replicate = true) {
  LaneWidths result;
  if (ahead != nullptr) *ahead = {};
  const WireList& wires = wiresOf(p);
  if (all != nullptr) all->assign(wires.size(), uint16_t{0});
  if (wires.empty()) return result;
  // Without a pack block nothing is wider than stereo, and without a channel block past the second channel no group
  // takes more than stereo: nothing to find.
  auto channelIndex = [](const Device& d) {
    const DeviceValue* v = d.setting("index");
    return v != nullptr && v->value >= 0.0 && v->value < graph::kMaxWidth ? static_cast<uint16_t>(v->value) : uint16_t{0};
  };
  bool any = false;
  forEachDevice(p, [&](const Device& d, const Track&) {
    if (any || !isAtomDevice(d)) return;
    const std::string_view atom = atomDeviceName(d);
    any = atom == "pack" || (atom == "channel" && channelIndex(d) >= 2);
  });
  if (!any && all == nullptr) return result;

  size_t blocks = 0;
  forEachTrack(p, [&](const Track& t, const Track*) { blocks += t.devices.size(); });
  std::vector<Dev> devs;
  devs.reserve(blocks);
  IdMap<uint32_t> indexOf;  // device id → devs
  indexOf.reserve(blocks);
  IdMap<bool> midi;         // track id → a MIDI track
  bool anyStereoLanes = false;  // SL.1: some lane module is set to stereo lanes (else every lane cable is mono lanes)
  std::vector<OffBlock> offs;             // CP.8: by devs index, ascending
  std::optional<MainLinks> mainLinks;     // … made at the first switched-off block outside every group
  std::optional<GroupIns> groupIns;       // … at the first switched-off group off its track's path
  forEachTrack(p, [&](const Track& t, const Track*) {
    midi.emplace(t.id.value, t.kind == TrackKind::Midi);
    const size_t first = devs.size();
    for (const DevicePtr& dp : t.devices) {
      const Device& d = *dp;
      Dev x;
      x.active = d.active;
      x.id = d.id;
      x.track = t.id.value;
      x.device = &d;
      if (isGroupDevice(d)) {
        x.rule = Rule::Group;
        if (const DeviceValue* v = d.setting(kStereoInputSetting)) x.stereoIn = v->value >= 0.5, x.monoLanes = v->value == kPairOrMonoLanes;
        if (const DeviceValue* v = d.setting(kLaneReplicaSetting)) {
          x.replica = true;
          x.perLane = static_cast<uint16_t>(v->value);
          anyStereoLanes = true;
        }
        if (d.setting(kLaneCountSetting) != nullptr) {  // SL.1: a module with an N: its kind is its setting
          x.module = true;
          x.moduleStereo = laneStereoOf(d);
          anyStereoLanes = anyStereoLanes || x.moduleStereo;
          const DeviceValue* lm = d.setting(kLaneModuleSetting);
          const LaneModule kind = lm != nullptr && lm->value >= 1.0 && lm->value <= 4.0 ? static_cast<LaneModule>(static_cast<uint8_t>(lm->value))
                                                                                         : LaneModule::None;
          x.laneIn = kind == LaneModule::Merge || kind == LaneModule::Unpack || d.setting(kMatrixStagesSetting) != nullptr;
          x.oneLane = x.laneIn && !x.moduleStereo && d.setting(kLaneCountSetting)->value == 1.0;
        }
      } else if (isAtomDevice(d)) {
        const std::string_view atom = atomDeviceName(d);
        if (atom == "pack") {
          x.rule = Rule::Pack;
        } else if (atom == "channel" && d.setting(kChannelWholeSetting) != nullptr) {
          x.whole = true;  // (joins a lane cable; 1 of anything else: `update`)
        } else if (atom == "channel") {
          x.rule = Rule::Fixed;  // (1)
          x.takes = static_cast<uint16_t>(channelIndex(d) + 1);
        } else {
          x.atom = true;
        }
      } else if (isValueDevice(d)) {
        x.rule = Rule::Join;
        x.control = true;
        x.both = stereoValueBlock(d);
        x.isMix = d.active && isGroupMixBlock(d);
      } else if (isMetaDevice(d)) {
        // A native engine: its first output's declared width (the lowering's takesMid rule: Noise, the Sampler), or —
        // inferred: the Wavetable, the Envelope, the analysers run per channel — what reaches it.
        const meta::Type* type = meta::findType(metaDeviceType(d));
        const bool inferred = type != nullptr && !type->outputs.empty() && type->outputs.front().width == graph::kWidthInfer;
        x.analyser = type != nullptr && type->analyser;
        uint16_t w = 0;
        if (type != nullptr)
          for (const meta::OutputSpec& o : type->outputs) w = std::max(w, o.width);
        if (!inferred) {
          x.rule = Rule::Fixed;
          x.out = std::max<uint16_t>(w, 1);
          x.takes = Dev::kEngine;
        }
      } else {
        x.rule = Rule::Fixed;
        x.out = graph::kWidthStereo;
        x.fixed = isPluginDevice(d);  // (one hosted instance: nothing to run per lane)
      }
      if (!d.active && x.rule != Rule::Group && !x.control) {
        x.rule = Rule::Join;
        x.passes = true;
        x.passIn = mainInputName(d);
        x.out = 1, x.takes = 0;
        x.atom = x.whole = false;
      }
      x.out0 = x.out;
      indexOf.emplace(d.id.value, static_cast<uint32_t>(devs.size()));
      devs.push_back(x);
    }
    for (size_t k = first; k < devs.size(); ++k)
      if (const DeviceId g = t.devices[k - first]->group; g.valid())
        if (const auto it = indexOf.find(g.value); it != indexOf.end()) devs[k].parent = it->second;
    for (size_t k = first; k < devs.size(); ++k)  // (in the lowering's copies the Mix is the replicated group's, not an instance's)
      if (const uint32_t g = devs[k].parent; devs[k].isMix && g != graph::kNone && devs[g].mix == graph::kNone && !devs[g].replica &&
                                             (devs[g].parent == graph::kNone || !devs[devs[g].parent].replica))
        devs[g].mix = static_cast<uint32_t>(k);
    // CP.8: what the switched-off blocks among them pass (lower.cpp: withGroupsOff, the main path, makeCallees' `bypass`).
    std::optional<MainPath> path;
    for (size_t k = first; k < devs.size(); ++k) {
      bool gone = false;
      for (uint32_t g = devs[k].parent, depth = 0; !gone && g != graph::kNone && depth <= kMaxGroupDepth; g = devs[g].parent, ++depth)
        gone = !devs[g].active;
      if (devs[k].active && !gone) continue;
      OffBlock o;
      o.gone = gone;
      if (!gone && devs[k].parent == graph::kNone) {
        if (!mainLinks) mainLinks.emplace(p);
        if (!path) path = mainPath(t, *mainLinks);
        if (const int32_t at = path->indexOf(devs[k].id); at >= 0) {
          const size_t i = static_cast<size_t>(at);
          o.onPath = true;
          if (i < path->links.size()) o.in = path->links[i];
          if (i + 1 < path->links.size()) o.out = path->links[i + 1];
        }
      }
      if (!gone && !o.onPath) {
        if (!groupIns && isGroupDevice(*devs[k].device)) groupIns.emplace(p);
        o = offBlockOf(p, *devs[k].device, groupIns ? &*groupIns : nullptr);
      }
      o.dev = static_cast<uint32_t>(k);
      offs.push_back(std::move(o));
    }
    for (size_t k = first; k < devs.size(); ++k)  // a group holding a plugin (at any depth) cannot be run per lane
      if (devs[k].fixed && devs[k].rule != Rule::Group)
        for (uint32_t g = devs[k].parent, depth = 0; g != graph::kNone && depth <= kMaxGroupDepth; g = devs[g].parent, ++depth)
          devs[g].fixed = true;
  });
  auto devOf = [&](DeviceId id) -> uint32_t {
    const auto it = id.valid() ? indexOf.find(id.value) : indexOf.end();
    return it != indexOf.end() ? it->second : graph::kNone;
  };
  std::vector<uint32_t> wholes;  // the picks of `whole` (none without a dynamic band)
  for (uint32_t k = 0; k < devs.size(); ++k)
    if (devs[k].whole) wholes.push_back(k);
  // The wires by target device (CSR), and by source device (who to look at again when a width grows).
  const uint32_t nw = static_cast<uint32_t>(wires.size());
  std::vector<uint32_t> to(nw, graph::kNone), from(nw, graph::kNone);
  auto offAt = [&](uint32_t k) -> const OffBlock* {  // CP.8
    const auto it = std::lower_bound(offs.begin(), offs.end(), k, [](const OffBlock& o, uint32_t v) { return o.dev < v; });
    return it != offs.end() && it->dev == k ? &*it : nullptr;
  };
  for (uint32_t i = 0; i < nw; ++i) {
    to[i] = wires[i].normal && wires[i].port != kValueOutput && normalOverridden(p, wires[i]) ? graph::kNone : devOf(wires[i].to);  // (MX.5: a signal that another cable replaces brings no lanes)
    from[i] = wires[i].fromNoteSource() || wires[i].fromMixerOut() ? graph::kNone : devOf(wires[i].from);
    if (!offs.empty()) {  // CP.8: a cable a switched-off block does not pass carries nothing
      if (const OffBlock* o = to[i] != graph::kNone ? offAt(to[i]) : nullptr; o != nullptr && !o->takes(wires[i])) to[i] = graph::kNone;
      if (const OffBlock* o = from[i] != graph::kNone ? offAt(from[i]) : nullptr; o != nullptr && !o->gives(wires[i])) from[i] = graph::kNone;
    }
    if (to[i] != graph::kNone) ++devs[to[i]].wireCount;
  }
  std::vector<uint32_t> into(nw), outBegin(devs.size() + 1, 0), outOf(nw);
  {
    uint32_t at = 0;
    for (Dev& d : devs) {
      d.firstWire = at;
      at += d.wireCount;
      d.wireCount = 0;
    }
    for (uint32_t i = 0; i < nw; ++i)
      if (to[i] != graph::kNone) into[devs[to[i]].firstWire + devs[to[i]].wireCount++] = i;
    for (uint32_t i = 0; i < nw; ++i)
      if (from[i] != graph::kNone) ++outBegin[from[i] + 1];
    for (size_t k = 1; k < outBegin.size(); ++k) outBegin[k] += outBegin[k - 1];
    std::vector<uint32_t> fill(outBegin.begin(), outBegin.end() - 1);
    for (uint32_t i = 0; i < nw; ++i)
      if (from[i] != graph::kNone) outOf[fill[from[i]]++] = i;
  }
  // What group k's In takes: 0 = any width, else the channel count its inside reads (memoised; nesting is a tree): every
  // cable out of the In terminal ends on a channel block, a declared-width engine or (FD.4) the main input of a group
  // inside that is itself such a group (the Matrix: its In feeds its first Mix stage, whose In feeds only channel blocks).
  // An analyser there takes nothing itself: what reads its output counts (BR25.A3: a display changes nothing that is heard).
  std::vector<uint16_t> takesIn(devs.size(), uint16_t{0xFFFE});  // 0xFFFE: not computed yet
  auto groupTakes = [&](auto&& self, uint32_t k, uint32_t depth) -> uint16_t {
    if (takesIn[k] != 0xFFFE) return takesIn[k];
    if (devs[k].oneLane) return takesIn[k] = 1;
    takesIn[k] = 0;  // (a cycle of groups feeding each other's main input from their In: any width)
    uint16_t n = 0;
    bool all = true, anyOut = false;
    std::vector<uint32_t> reads;  // the cables that carry what the In terminal gives
    for (uint32_t j = outBegin[k]; j < outBegin[k + 1]; ++j)
      if (wires[outOf[j]].port == kGroupInPort) reads.push_back(outOf[j]);
    std::vector<uint32_t> shown;  // the analysers among their ends (each once: they may stand in a loop)
    for (size_t at = 0; at < reads.size(); ++at) {
      const Wire& w = wires[reads[at]];
      const uint32_t t = to[reads[at]];
      if (t != graph::kNone && devs[t].analyser) {
        if (std::find(shown.begin(), shown.end(), t) != shown.end()) continue;
        shown.push_back(t);
        reads.insert(reads.end(), outOf.begin() + outBegin[t], outOf.begin() + outBegin[t + 1]);
        continue;
      }
      uint16_t takes = t != graph::kNone ? devs[t].takes : uint16_t{0};
      if (t != graph::kNone && devs[t].rule == Rule::Group && devs[t].active && w.param == kMainPort && depth < 16)
        takes = self(self, t, depth + 1);
      else if (takes != 0 && takes != Dev::kEngine) devs[k].pair = true;  // SL.3: a `channel` block reads In itself
      anyOut = true;
      if (takes == 0) all = false;
      else n = std::max<uint16_t>(n, takes == Dev::kEngine ? graph::kWidthStereo : takes);
    }
    return takesIn[k] = all && anyOut && n >= graph::kWidthStereo ? n : uint16_t{0};
  };
  // BR25.A (lanes.h "MERGED cables"): the module that takes a left / right pair whose wall wire i goes through, into the main
  // input of a group inside it (a Sidechain input: the detector hears one pair as well). Not a module with a number of
  // lanes of its own: its inside runs on lanes.
  std::vector<uint32_t> wall(nw, graph::kNone);
  for (uint32_t i = 0; i < nw; ++i) {
    if (to[i] == graph::kNone || from[i] == graph::kNone || devs[to[i]].rule != Rule::Group || wires[i].param == kGroupOutPort) continue;
    for (uint32_t g = devs[to[i]].parent, depth = 0; g != graph::kNone && depth <= kMaxGroupDepth; g = devs[g].parent, ++depth) {
      uint32_t f = from[i];
      for (uint32_t up = 0; f != graph::kNone && f != g && up <= kMaxGroupDepth; ++up) f = devs[f].parent;
      if (f == g) break;  // (the wire is inside g)
      const Dev& m = devs[g];
      if (m.active && m.stereoIn && !m.monoLanes && !m.module && !m.replica) {
        wall[i] = g;
        break;
      }
    }
  }
  // Whether the lanes of wire i into the main input of group `d` are merged before it.
  auto mergedInto = [&](uint32_t i, const Dev& d) { return d.merges || (wall[i] != graph::kNone && !devs[wall[i]].rep); };
  // What wire i carries now.
  auto carried = [&](uint32_t i) -> uint16_t {
    const Wire& w = wires[i];
    if (w.fromMixerOut()) return graph::kWidthStereo;
    if (w.fromNoteSource()) {
      const auto it = midi.find(w.noteSource.value);
      return it != midi.end() && it->second ? graph::kWidthMono : graph::kWidthStereo;
    }
    if (from[i] == graph::kNone) return graph::kWidthMono;
    const Dev& d = devs[from[i]];
    return d.rule == Rule::Group && w.port == kGroupInPort ? d.in : d.out;
  };
  // The innermost group around device k that runs once per lane (none: kNone); whether device k is inside group g (or is it).
  auto perLaneAround = [&](uint32_t k) {
    uint32_t g = devs[k].parent;
    for (uint32_t depth = 0; g != graph::kNone && !devs[g].rep && depth <= kMaxGroupDepth; ++depth) g = devs[g].parent;
    return g != graph::kNone && devs[g].rep ? g : graph::kNone;
  };
  auto insideOf = [&](uint32_t k, uint32_t g) {
    for (uint32_t depth = 0; k != graph::kNone && depth <= kMaxGroupDepth + 1; k = devs[k].parent, ++depth)
      if (k == g) return true;
    return false;
  };
  // BR25.A2: cables of N mono lanes into a control of a module that runs on N stereo lanes: they come as N stereo lanes, lane k's
  // value on both its channels (`fanned`). Found by the rounds below.
  std::vector<uint8_t> twice(nw, 0);
  auto twoOf = [](uint16_t lanes) { return static_cast<uint16_t>(2 * lanes); };
  std::vector<uint8_t> refused(nw, 0);  // BR25.A2: cables into a control that are left out (LaneWidths::refused)
  // What wire i brings to device `d`. Into a CONTROL (a value block's) the lowering gives a lane cable's every lane, but
  // of a mono or stereo signal the first channel, and across tracks always the first (lower.h "Lane cables"): so a
  // stereo signal fed back into a control of the block that made it (a Utility's output into its Gain) stays what it is.
  auto arriving = [&](uint32_t i, const Dev& d) -> uint16_t {
    if (refused[i] != 0) return graph::kWidthMono;
    const uint16_t w = carried(i);
    if (!d.control) return w;
    const bool cross = from[i] != graph::kNone && devs[from[i]].track != d.track;
    if (twice[i] != 0) return twoOf(w);
    return (w > graph::kWidthStereo || d.both) && !cross ? w : graph::kWidthMono;
  };
  auto cap = [](uint32_t w) { return static_cast<uint16_t>(std::min<uint32_t>(w, graph::kMaxWidth)); };
  // VS.11: what a `whole` pick gives: the lane cable that reaches it, when the band around it filters as many. Of another number
  // (a sidechain's) it is a pick as any (1), or the band would play as many lanes as its sidechain has.
  auto passed = [&](const Dev& d) -> uint16_t {
    uint16_t w = 1;
    for (uint32_t k = 0; k < d.wireCount; ++k) w = std::max(w, arriving(into[d.firstWire + k], d));
    return w > graph::kWidthStereo && d.parent != graph::kNone && w == devs[d.parent].in ? w : graph::kWidthMono;
  };
  // Whether wire i into switched-off block `d` is what it passes on.
  auto passedOn = [&](uint32_t i, const Dev& d) { return !d.passes || wires[i].param == kMainPort || wires[i].param == d.passIn; };
  // One device's widths from the wires into it; true when one grew.
  auto update = [&](Dev& d) {
    uint16_t in = d.in, out = d.out;
    bool grewIn = false;
    switch (d.rule) {
      case Rule::Fixed: return false;
      case Rule::Join:
        for (uint32_t k = 0; k < d.wireCount; ++k)
          if (!d.whole && passedOn(into[d.firstWire + k], d)) out = std::max(out, arriving(into[d.firstWire + k], d));
        if (d.whole) out = std::max(out, passed(d));
        break;
      case Rule::Group: {
        uint16_t raw = d.inRaw;
        for (uint32_t k = 0; k < d.wireCount; ++k) {
          const uint32_t i = into[d.firstWire + k];
          if (wires[i].param != kGroupOutPort) raw = std::max(raw, mergedInto(i, d) ? std::min(carried(i), graph::kWidthStereo) : carried(i));
          else if (d.active && !d.rep) out = std::max(out, carried(i));  // (SL.3: run per lane, its output is its input's lanes)
        }
        if (d.mix != graph::kNone && d.active && !d.rep && devs[d.mix].out > graph::kWidthStereo) out = std::max(out, devs[d.mix].out);  // BR25.A2
        d.inRaw = raw;
        in = raw;
        // BR.Z2 (lanes.h LaneWidths::fanned): nothing wider than stereo reaches a group that reads its In at N
        // channels (more than 2, or a lane module's one): the stereo signal is fanned out to them, and its In terminal carries N.
        if (raw == graph::kWidthStereo && d.active && !d.rep && !d.replica)
          if (const uint16_t n = groupTakes(groupTakes, static_cast<uint32_t>(&d - devs.data()), 0); n != 0) in = n;
        // BR25.A2: once per lane: N stereo lanes in (a stereo signal, or N mono lanes, given to every lane: `fanned`) and out.
        if (d.perLane != 0 && d.active) in = std::max(in, twoOf(d.perLane)), out = std::max(out, twoOf(d.perLane));
        if (in != d.in) grewIn = true;
        if (!d.active || d.rep) out = std::max(out, in);  // switched off: what reaches it passes on
        break;
      }
      case Rule::Pack: {
        // Its inputs by name (two on the block; a wire into each is usual, several add: the widest).
        std::string_view names[2];
        uint16_t width[2] = {1, 1};
        uint32_t n = 0;
        for (uint32_t k = 0; k < d.wireCount; ++k) {
          const uint32_t i = into[d.firstWire + k];
          uint32_t s = 0;
          while (s < n && names[s] != wires[i].param) ++s;
          if (s == n) {
            if (n == 2) continue;  // (no such input: the lowering leaves the wire out)
            names[n++] = wires[i].param;
          }
          width[s] = std::max(width[s], carried(i));
        }
        out = std::max(out, cap(static_cast<uint32_t>(width[0]) + width[1]));
        break;
      }
    }
    const bool grew = grewIn || in != d.in || out != d.out;
    d.in = in, d.out = out;
    return grew;
  };
  std::vector<WireId> conflicts;
  // SL.1 (lanes.h "STEREO LANES"): the KIND of every lane cable, only when some lane module is set to stereo lanes (else
  // all are mono lanes: nothing to follow). A kind starts at a lane module's output (its own setting) and at everything
  // inside a lane module (the module's kind); from there it passes forward along the cables wider than stereo to the
  // blocks and group sides that have none yet. A bare `pack` block outside every lane module has NO kind (a hand-built
  // cable: counted as mono lanes, and it may meet either kind). A lane cable that brings the other kind to a place that
  // has one is a CONFLICT: it is listed and passes nothing on. Each place gets its kind once: linear in devices + wires.
  auto followKinds = [&] {
    if (!anyStereoLanes) return;
    std::vector<uint32_t> walk;
    for (uint32_t k = 0; k < devs.size(); ++k) {
      Dev& d = devs[k];
      uint8_t owner = kNoKind;  // the innermost lane module holding it
      for (uint32_t g = d.parent, depth = 0; g != graph::kNone && depth <= kMaxGroupDepth; g = devs[g].parent, ++depth)
        if (devs[g].module) {
          owner = devs[g].moduleStereo ? kStereoLanes : kMonoLanes;
          break;
        }
      if (d.rule == Rule::Fixed) continue;  // (a channel pick, a fixed-width engine: no lane cable leaves it)
      if (d.module) {
        d.kindOut = d.moduleStereo ? kStereoLanes : kMonoLanes;
        d.kindIn = d.laneIn ? d.kindOut : owner;
      } else if (owner != kNoKind) {
        d.kindIn = d.kindOut = owner;
      }
      if (d.perLane != 0) d.kindIn = d.kindOut = kStereoLanes;  // BR25.A2
      if (d.kindIn != kNoKind || d.kindOut != kNoKind) walk.push_back(k);
    }
    for (size_t at = 0; at < walk.size(); ++at) {
      const uint32_t k = walk[at];
      // A switched-off group passes what reaches it; so does one that runs per lane (SL.3: its lanes are its input's).
      if (devs[k].rule == Rule::Group && (!devs[k].active || devs[k].rep || devs[k].replica) && devs[k].kindOut == kNoKind)
        devs[k].kindOut = devs[k].kindIn;
      if (const uint32_t g = devs[k].parent; devs[k].isMix && g != graph::kNone && devs[g].mix == k && devs[g].kindOut == kNoKind &&
                                             devs[k].out > graph::kWidthStereo) {
        devs[g].kindOut = devs[k].kindOut;
        walk.push_back(g);
      }
      for (uint32_t j = outBegin[k]; j < outBegin[k + 1]; ++j) {
        const uint32_t i = outOf[j], t = to[i];
        if (t == graph::kNone) continue;
        const Dev& f = devs[k];
        uint8_t kind = f.rule == Rule::Group && wires[i].port == kGroupInPort ? f.kindIn : f.kindOut;
        Dev& d = devs[t];
        if (twice[i] != 0) kind = kStereoLanes;
        if (kind == kNoKind || d.rule == Rule::Fixed || d.rule == Rule::Pack || arriving(i, d) <= graph::kWidthStereo || !passedOn(i, d)) continue;
        if (d.rule == Rule::Group && wires[i].param != kGroupOutPort && (mergedInto(i, d) || d.perLane != 0)) continue;  // (either kind)
        uint8_t& here = d.rule == Rule::Group && wires[i].param != kGroupOutPort ? d.kindIn : d.kindOut;
        if (here == kNoKind) {
          here = kind;
          walk.push_back(t);
        } else if (here != kind) {
          conflicts.push_back(wires[i].id);
        }
      }
    }
    std::sort(conflicts.begin(), conflicts.end());
    conflicts.erase(std::unique(conflicts.begin(), conflicts.end()), conflicts.end());
  };
  // SL.3 (lanes.h "REPLICATED GROUPS"): whether group k, as the widths and kinds now stand, runs once per stereo lane.
  auto runsPerLane = [&](uint32_t k) {
    const Dev& g = devs[k];
    if (!replicate || g.rule != Rule::Group || !g.active || g.module || g.fixed || g.replica) return false;
    if (g.in <= graph::kWidthStereo || g.in % 2 != 0 || g.kindIn != kStereoLanes) return false;
    const uint16_t n = groupTakes(groupTakes, k, 0);
    return (n == graph::kWidthStereo && (devs[k].pair || g.stereoIn)) || (n == 0 && g.stereoIn);
  };
  // BR25.A (lanes.h "MERGED cables"): whether group k's main input takes one left / right pair (its own `channel` blocks
  // read it, or it says so): the groups of runsPerLane and those that cannot run per lane. Not a Merge, an Unpack or a
  // Matrix: they take their own N. One that only passes In on (to a group or an engine inside it) takes any width: the
  // lanes are merged where they are read.
  auto takesPair = [&](uint32_t k) {
    if (devs[k].rule != Rule::Group || !devs[k].active || devs[k].laneIn || devs[k].replica) return false;
    const uint16_t n = groupTakes(groupTakes, k, 0);
    const Dev& g = devs[k];
    return n == graph::kWidthStereo ? g.pair || g.stereoIn : n == 0 && g.stereoIn && !(g.monoLanes && g.kindIn != kStereoLanes);
  };
  // Those that merge whatever reaches them: every one in a project without stereo lanes (one round then).
  auto mergeAhead = [&] {
    for (uint32_t k = 0; k < devs.size(); ++k)
      devs[k].merges = devs[k].perLane == 0 && (!anyStereoLanes || !replicate || devs[k].module || devs[k].fixed) && takesPair(k);
  };
  mergeAhead();
  // BR25.A2 (lanes.h "REPLICATED GROUPS"): a module that takes its signal apart into left and right and gets N lanes on a
  // CONTROL, which reach the place where it does so: a `pack` that puts its two sides together again (N lefts, then N
  // rights: no order of lanes) or a `channel` pick (one lane of the N). One lane at a time both are what they are meant to
  // be, so it runs once per lane. True: a round found something (one module, or a cable that has to be refused).
  std::vector<uint32_t> walked, walkMark(devs.size() * 2, 0);
  uint32_t walkNow = 0;
  // Back from cable i along the cables wider than stereo: the cables into controls that bring its lanes (into `found`), or,
  // with `through`, on through the controls. Returns whether device `own`'s output is met on the way (not walked past).
  auto lanesBehind = [&](uint32_t i, uint32_t own, bool through, std::vector<uint32_t>& found) {
    ++walkNow;
    walked.assign(1, i);
    bool met = false;
    for (size_t at = 0; at < walked.size(); ++at) {
      const uint32_t s = from[walked[at]];
      if (s == graph::kNone) continue;
      const Dev& d = devs[s];
      const bool atIn = d.rule == Rule::Group && wires[walked[at]].port == kGroupInPort;
      if (s == own && !atIn) {
        met = true;
        continue;
      }
      if (std::exchange(walkMark[s * 2 + (atIn ? 1 : 0)], walkNow) == walkNow) continue;
      if (d.perLane != 0 && !d.replica && !atIn)  // a module that runs per lane already: its lanes are those of its controls
        for (uint32_t w = 0; w < nw; ++w)
          if (to[w] != graph::kNone && devs[to[w]].control && arriving(w, devs[to[w]]) > graph::kWidthStereo && insideOf(to[w], s) && !insideOf(from[w], s)) {
            if (through) walked.push_back(w);
            else found.push_back(w);
          }
      for (uint32_t j = 0; j < d.wireCount; ++j) {
        const uint32_t w = into[d.firstWire + j];
        if (arriving(w, d) <= graph::kWidthStereo) continue;
        if (d.rule == Rule::Group && d.active && (wires[w].param == kGroupOutPort) == atIn) continue;  // (its other side)
        if (d.control && !through) found.push_back(w);
        else walked.push_back(w);
      }
    }
    return met;
  };
  auto lanesOf = [&](uint32_t i) -> uint32_t {
    const Dev& f = devs[from[i]];
    const bool stereo = (f.rule == Rule::Group && wires[i].port == kGroupInPort ? f.kindIn : f.kindOut) == kStereoLanes;
    return LaneShape::ofWidth(carried(i), stereo).lanes;
  };
  // A group's Mix with lanes (lower.h "Group Mix"): what reaches its Out terminal, and whether the lanes meet as many (or one
  // signal without a side, which every lane takes) there and in the dry signal. A stereo dry beside N lanes is fanned (`widened`).
  auto wetOf = [&](uint32_t g) {
    uint16_t wet = graph::kWidthMono;
    for (uint32_t j = 0; j < devs[g].wireCount; ++j)
      if (const uint32_t i = into[devs[g].firstWire + j]; wires[i].param == kGroupOutPort) wet = std::max(wet, carried(i));
    return wet;
  };
  auto mixFits = [&](uint32_t k) {
    const uint32_t g = devs[k].parent;
    if (devs[g].mix != k || !devs[g].active || devs[g].rep) return true;  // (another Mix block is the group's; per lane already)
    const uint16_t n = devs[k].out, wet = wetOf(g), dry = devs[g].in;
    if (perLaneAround(k) != graph::kNone) return false;  // (the group is copied per lane, its Mix is one block for all)
    return wet == n ? dry == n || dry <= graph::kWidthStereo : wet == graph::kWidthMono && (dry == n || dry == graph::kWidthMono);
  };
  auto lanesOnControls = [&] {
    std::vector<uint32_t> out, none;  // `out`: the cables of the first module that cannot run per lane
    for (uint32_t k = 0; k < devs.size(); ++k) {
      const Dev& x = devs[k];
      const bool pick = x.rule == Rule::Fixed && x.takes != 0 && x.takes <= graph::kWidthStereo;
      const bool mix = x.isMix && x.parent != graph::kNone && x.out > graph::kWidthStereo;
      if (mix && mixFits(k)) continue;
      if (!x.active || (x.rule != Rule::Pack && !pick && !mix)) continue;
      const auto reads = std::span(into).subspan(x.firstWire, x.wireCount);
      if (std::none_of(reads.begin(), reads.end(), [&](uint32_t i) { return carried(i) > graph::kWidthStereo; })) continue;
      if (!mix && perLaneAround(k) != graph::kNone) continue;
      // The module it is part of: the innermost group around it that takes a pair. Not across a module with lanes of its own.
      auto ends = [&](uint32_t g) { return !devs[g].active || devs[g].module || devs[g].replica; };
      uint32_t g = x.parent;
      for (uint32_t depth = 0; !mix && g != graph::kNone && !ends(g) && !takesPair(g) && depth <= kMaxGroupDepth; ++depth) g = devs[g].parent;
      if (!mix && (g == graph::kNone || ends(g) || !takesPair(g))) continue;
      std::vector<uint32_t> on;
      for (const uint32_t i : reads) {
        if (carried(i) <= graph::kWidthStereo) continue;
        if (mix) on.push_back(i);
        else lanesBehind(i, graph::kNone, false, on);
      }
      // (A cable from one of its controls to another: on to what drives the first. Lanes made inside it lead nowhere: kept.)
      std::vector<uint32_t> gone;
      for (size_t at = 0; at < on.size();) {
        std::vector<uint32_t> more;
        if (insideOf(from[on[at]], g)) lanesBehind(on[at], graph::kNone, false, more);
        if (more.empty()) {
          ++at;
          continue;
        }
        gone.push_back(on[at]);
        on.erase(on.begin() + static_cast<std::ptrdiff_t>(at));
        for (const uint32_t i : more)
          if (std::find(on.begin(), on.end(), i) == on.end() && std::find(gone.begin(), gone.end(), i) == gone.end()) on.push_back(i);
      }
      // (What the module itself puts out comes back as lanes once it runs per lane: a loop decides nothing here.)
      std::erase_if(on, [&](uint32_t i) { return lanesBehind(i, g, true, none); });
      if (on.empty()) continue;
      const uint32_t n = lanesOf(on.front());
      bool fits = replicate && !devs[g].fixed && n >= 2 && n <= kMaxStereoLaneCount;
      if (mix) fits = fits && !ends(g) && perLaneAround(k) == graph::kNone && wetOf(g) <= graph::kWidthStereo;
      for (const uint32_t i : on) fits = fits && !insideOf(from[i], g);
      for (uint32_t j = 0; j < devs[g].wireCount && fits; ++j)  // what its main input gets: stereo, or as many lanes
        if (const uint32_t i = into[devs[g].firstWire + j]; wires[i].param != kGroupOutPort && carried(i) > graph::kWidthStereo)
          fits = (from[i] != graph::kNone && lanesOf(i) == n) || lanesBehind(i, g, true, none);
      std::vector<uint32_t> odd;  // lane cables into its controls with another number of lanes: those are refused
      for (uint32_t i = 0; i < nw && fits; ++i)
        if (to[i] != graph::kNone && from[i] != graph::kNone && devs[to[i]].control && arriving(i, devs[to[i]]) > graph::kWidthStereo &&
            insideOf(to[i], g) && !insideOf(from[i], g) && lanesOf(i) != n && !lanesBehind(i, g, true, none))
          odd.push_back(i);
      if (fits && odd.empty()) {
        for (uint32_t in = 0; in < devs.size(); ++in)  // (one inside it that was found first runs with it)
          if (!devs[in].replica && devs[in].perLane != 0 && insideOf(in, g)) devs[in].perLane = 0;
        devs[g].perLane = static_cast<uint16_t>(n);
        devs[g].merges = false;
        if (!std::exchange(anyStereoLanes, true)) mergeAhead();
        return true;
      }
      if (out.empty()) out = fits ? std::move(odd) : std::move(on);
    }
    for (const uint32_t i : out) refused[i] = 1;
    return !out.empty();
  };
  // The cables of N mono lanes into the controls of a module on N stereo lanes that are not found yet.
  auto mark = [&] {
    bool found = false;
    for (uint32_t i = 0; i < nw && anyStereoLanes; ++i) {
      if (twice[i] != 0 || to[i] == graph::kNone || from[i] == graph::kNone || !devs[to[i]].control) continue;
      const uint16_t w = arriving(i, devs[to[i]]);
      if (w <= graph::kWidthStereo || lanesOf(i) != w) continue;
      uint32_t g = devs[to[i]].parent;
      for (uint32_t depth = 0; g != graph::kNone && depth <= kMaxGroupDepth && !devs[g].module && !insideOf(from[i], g); ++depth) {
        if (devs[g].kindIn == kStereoLanes && devs[g].in == 2 * w) {
          twice[i] = 1, found = true;
          break;
        }
        g = devs[g].parent;
      }
    }
    return found;
  };
  // The widths, then the kinds; again from the start whenever that finds another group that runs per lane (its output
  // then carries its input's lanes: what follows it sees a lane cable), and, once there is none, whenever a lane cable
  // reaches a group that takes a pair and does not run per lane (mono lanes: merged before it, so what follows it is
  // stereo and the groups that run per lane are found anew). Groups are only ever added to either: two or three rounds in
  // practice; one without a stereo-lane module.
  for (bool first = true;; first = false) {
    if (!first)
      for (Dev& d : devs) {
        d.in = d.inRaw = 1, d.out = d.out0;
        d.kindIn = d.kindOut = kNoKind;
      }
    conflicts.clear();
    std::vector<uint32_t> todo;
    std::vector<uint8_t> queued(devs.size(), 1);
    todo.reserve(devs.size());
    for (uint32_t k = static_cast<uint32_t>(devs.size()); k-- > 0;) todo.push_back(k);
    while (!todo.empty()) {
      const uint32_t k = todo.back();
      todo.pop_back();
      queued[k] = 0;
      if (!update(devs[k])) continue;
      if (const uint32_t next = devs[k].parent; devs[k].isMix && next != graph::kNone && queued[next] == 0) {
        queued[next] = 1;
        todo.push_back(next);
      }
      if (devs[k].rule == Rule::Group)
        for (const uint32_t next : wholes)  // (they compare with its input: passed)
          if (devs[next].parent == k && queued[next] == 0) {
            queued[next] = 1;
            todo.push_back(next);
          }
      for (uint32_t j = outBegin[k]; j < outBegin[k + 1]; ++j)
        if (const uint32_t next = to[outOf[j]]; next != graph::kNone && queued[next] == 0) {
          queued[next] = 1;
          todo.push_back(next);
        }
    }
    followKinds();
    bool found = false;
    if (anyStereoLanes)
      for (uint32_t k = 0; k < devs.size(); ++k)
        if (!devs[k].rep && runsPerLane(k)) devs[k].rep = found = true;
    if (found) continue;
    if (anyStereoLanes)
      for (uint32_t k = 0; k < devs.size(); ++k)
        if (!devs[k].merges && !devs[k].rep && devs[k].in > graph::kWidthStereo && takesPair(k)) devs[k].merges = found = true;
    if (!found && mark()) continue;
    if (!found && !lanesOnControls()) break;
    for (Dev& d : devs) d.rep = !d.replica && d.perLane != 0;
    std::fill(twice.begin(), twice.end(), uint8_t{0});
  }
  LaneShape aheadShape;
  if (ahead != nullptr) {
    // Forward from the input asked about, a block at a time, to the first blocks that carry a lane cable. A group is
    // two places: its inside's start (a signal into its main or any other input leaves its In terminal) and its
    // output (a signal into its Out terminal leaves the group).
    constexpr size_t kAheadDepth = 256;
    std::vector<std::pair<uint32_t, bool>> todoAhead;  // (device, at a group's Out terminal)
    std::vector<uint8_t> seen(devs.size() * 2, 0);
    auto push = [&](uint32_t k, bool atOut) {
      if (k == graph::kNone || seen[k * 2 + (atOut ? 1 : 0)] != 0) return;
      seen[k * 2 + (atOut ? 1 : 0)] = 1;
      todoAhead.emplace_back(k, atOut);
    };
    push(devOf(aheadTo), aheadParam == kGroupOutPort);
    uint16_t found = 0;
    bool clash = false;
    for (size_t at = 0; at < todoAhead.size() && at < kAheadDepth; ++at) {
      const auto [k, atOut] = todoAhead[at];
      const Dev& d = devs[k];
      if (d.rule == Rule::Fixed || d.rule == Rule::Pack) continue;  // a channel pick, a fixed-width block, a lane of a pack
      const bool group = d.rule == Rule::Group;
      if (!d.active && !group) continue;
      const uint16_t width = group && !atOut ? d.in : d.out;
      if (width > graph::kWidthStereo) {
        const bool stereo = (group && !atOut ? d.kindIn : d.kindOut) == kStereoLanes;
        clash = clash || (found != 0 && (found != width || stereo != aheadShape.stereo));
        found = width;
        aheadShape = LaneShape::ofWidth(width, stereo);
        continue;
      }
      if (width == graph::kWidthStereo) continue;  // a stereo signal: no lane cable to follow
      for (uint32_t j = outBegin[k]; j < outBegin[k + 1]; ++j) {
        const Wire& w = wires[outOf[j]];
        if (group && (w.port == kGroupInPort) == atOut) continue;  // (the other side of the group)
        if (to[outOf[j]] != graph::kNone) push(to[outOf[j]], w.param == kGroupOutPort);
      }
    }
    *ahead = clash ? LaneShape{} : aheadShape;
  }
  // BR25.A (lanes.h "MERGED cables"): whether lane cable i ends where one stereo signal is taken.
  auto intoStereo = [&](uint32_t i) {
    if (wires[i].toMixer() || wires[i].toRecordInput()) return true;
    if (to[i] == graph::kNone) return false;
    const Dev& d = devs[to[i]];
    if (d.rule == Rule::Group) return wires[i].param != kGroupOutPort && mergedInto(i, d);
    return d.rule == Rule::Fixed && (d.takes == 0 || d.takes == Dev::kEngine) && signalInputOf(*d.device, wires[i].param);
  };
  for (uint32_t i = 0; i < nw; ++i) {
    const uint16_t w = carried(i);
    if (all != nullptr) (*all)[i] = w;
    if (w <= graph::kWidthStereo) continue;
    result.wide.emplace_back(wires[i].id, w);
    if (intoStereo(i)) result.merged.emplace_back(wires[i].id, w);
    if (from[i] != graph::kNone && w % 2 == 0) {  // SL.1: its kind is its source's
      const Dev& f = devs[from[i]];
      if ((f.rule == Rule::Group && wires[i].port == kGroupInPort ? f.kindIn : f.kindOut) == kStereoLanes)
        result.stereoWires.push_back(wires[i].id);
    }
  }
  result.conflicts = std::move(conflicts);
  for (uint32_t i = 0; i < nw; ++i)
    if (refused[i] != 0) result.refused.push_back(wires[i].id);
  // (the wire list is sorted by id)
  // The bound groups (groupTakes above): what reaches the main input is neither mono nor as wide as the inside reads.
  // SL.3: not a group that runs once per stereo lane — listed in `replicated` with its lane count instead.
  for (uint32_t k = 0; k < devs.size(); ++k) {
    const Dev& g = devs[k];
    if (g.rule != Rule::Group || !g.active || (g.inRaw <= graph::kWidthMono && g.perLane == 0)) continue;
    if (g.rep) {
      if (g.in > graph::kWidthStereo && g.in % 2 == 0 && g.kindIn == kStereoLanes && g.out == g.in)
        result.replicated.emplace_back(g.id, static_cast<uint16_t>(g.in / 2));
      continue;
    }
    if (const uint16_t n = groupTakes(groupTakes, k, 0); n != 0 && g.in != n && (n != graph::kWidthStereo || g.laneIn))
      result.bound.emplace_back(g.id, n);
  }
  for (const Dev& d : devs)  // BR25.A
    if (d.rule == Rule::Group && d.active && d.in > graph::kWidthStereo && d.out <= graph::kWidthStereo) result.narrowed.emplace_back(d.id, d.in);
  std::sort(result.narrowed.begin(), result.narrowed.end());
  for (const Dev& d : devs)  // BR25.A2
    if (d.mix != graph::kNone && d.active && !d.rep && d.in == graph::kWidthStereo && d.out > graph::kWidthStereo) result.widened.emplace_back(d.id, d.out);
  std::sort(result.widened.begin(), result.widened.end());
  for (const Dev& d : devs)
    if (d.whole && d.active && passed(d) > graph::kWidthStereo && d.kindOut != kStereoLanes) result.whole.push_back(d.id);
  std::sort(result.whole.begin(), result.whole.end());
  std::sort(result.bound.begin(), result.bound.end());
  std::sort(result.replicated.begin(), result.replicated.end());
  // BR.Z2 (lanes.h LaneWidths::fanned): the stereo cables into an input where more channels are expected. (wires is
  // sorted by id: so is the list.)
  for (uint32_t i = 0; i < nw; ++i) {
    if (to[i] == graph::kNone) continue;
    const Dev& d = devs[to[i]];
    if (twice[i] != 0 || (d.active && d.perLane != 0 && carried(i) == d.perLane && carried(i) > graph::kWidthStereo && wires[i].param != kGroupOutPort)) {
      result.fanned.emplace_back(wires[i].id, twoOf(carried(i)));  // BR25.A2: N mono lanes to N stereo lanes
      continue;
    }
    if (wires[i].fromMixerOut() || carried(i) != graph::kWidthStereo) continue;
    // (BR25.A2: a control that takes left and right, with lanes on it: a stereo cable goes to them as into any block)
    if (d.control && (!d.both || d.out <= graph::kWidthStereo || from[i] == graph::kNone || devs[from[i]].track != d.track)) continue;
    if (d.rule != Rule::Group && d.rule != Rule::Join) continue;  // (CP.8: a switched-off block passes the lanes on)
    const uint16_t want = d.rule == Rule::Group && wires[i].param != kGroupOutPort ? d.in : d.out;
    if (want == graph::kWidthStereo || (want == graph::kWidthMono && !d.oneLane)) continue;
    if (d.rule == Rule::Group && result.boundOf(d.id) != 0) continue;  // (refused as a whole)
    result.fanned.emplace_back(wires[i].id, want);
  }
  // FD.5: the modules on a lane cable (a bound group refuses its cable: none).
  // SL.1: N in lanes by the cable's kind; a group whose two sides carry different kinds is on neither cable.
  for (const Dev& d : devs) {
    if (!d.active || d.out <= graph::kWidthStereo) continue;
    if (d.rule == Rule::Group ? d.in == d.out && result.boundOf(d.id) == 0 : d.rule == Rule::Join && d.atom) {
      if (d.rule == Rule::Group && d.kindIn != kNoKind && d.kindOut != kNoKind && d.kindIn != d.kindOut) continue;
      const LaneShape shape = LaneShape::ofWidth(d.out, d.kindOut == kStereoLanes);
      result.on.emplace_back(d.id, shape.lanes);
      if (shape.stereo) result.stereoOn.push_back(d.id);
    }
  }
  // BR20.B (ticket 2026-12-20_13-16-44): a group whose main input carries no lane cable but whose inside a lane cable
  // from OUTSIDE reaches — onto a control (a Matrix's lanes onto a Phase Accumulator's Frequency) or any block inside —
  // and whose Out carries that cable's width is on it too: its controls get the lane tabs, the Spread column and the
  // mask like any per-lane module. Not a lane module (its inside is its own: Spread, Pack make their lanes inside).
  {
    auto inside = [&](uint32_t dev, uint32_t g) {
      for (uint32_t k = dev, step = 0; k != graph::kNone && step < 64; k = devs[k].parent, ++step)
        if (k == g) return true;
      return false;
    };
    for (uint32_t i = 0; i < nw; ++i) {
      if (to[i] == graph::kNone || wires[i].toMixer()) continue;
      const uint16_t w = arriving(i, devs[to[i]]);
      if (w <= graph::kWidthStereo) continue;
      for (uint32_t g = devs[to[i]].parent, step = 0; g != graph::kNone && step < 64; g = devs[g].parent, ++step) {
        if (from[i] != graph::kNone && inside(from[i], g)) break;  // a cable inside g: not one reaching it
        const Dev& d = devs[g];
        if (d.rule != Rule::Group || !d.active || d.module || d.in > graph::kWidthStereo || d.out != w ||
            result.boundOf(d.id) != 0)
          continue;
        const auto dup = std::find_if(result.on.begin(), result.on.end(), [&](const auto& e) { return e.first == d.id; });
        if (dup != result.on.end()) continue;
        const LaneShape shape = LaneShape::ofWidth(d.out, d.kindOut == kStereoLanes);
        result.on.emplace_back(d.id, shape.lanes);
        if (shape.stereo) result.stereoOn.push_back(d.id);
      }
    }
  }
  std::sort(result.on.begin(), result.on.end());
  std::sort(result.stereoOn.begin(), result.stereoOn.end());
  return result;
}

}  // namespace

LaneWidths laneWidths(const Project& p, bool replicate) { return solve(p, {}, {}, nullptr, nullptr, replicate); }

LaneShape laneShapeAhead(const Project& p, DeviceId to, std::string_view param) {
  LaneShape ahead;
  (void)solve(p, to, param, &ahead);
  return ahead;
}
uint32_t laneWidthAhead(const Project& p, DeviceId to, std::string_view param) { return laneShapeAhead(p, to, param).channels(); }

// ---- FD.9: the modules on one lane cable (lanes.h laneCableModules) --------------------------------------------------

namespace {

// Which sides of a module that has an N carry its N lanes.
struct LaneSides {
  bool in = false, out = false;
  bool any() const noexcept { return in || out; }
};
LaneSides laneSidesOf(const Project& p, const Device& d) {
  if (!isGroupDevice(d) || d.setting(kLaneCountSetting) == nullptr) return {};
  if (const std::optional<LaneModuleInfo> lm = laneModuleInfo(p, d.id)) {
    const bool makes = lm->kind == LaneModule::Lanes || lm->kind == LaneModule::Pack;
    return {!makes, makes};
  }
  if (matrixInfo(p, d.id)) return {true, true};
  if (spreadInfo(p, d.id)) return {false, true};
  return {};
}

}  // namespace

namespace {

// The walk both laneCableModules and laneCableEdges read: every device's kind, every wire's two ends, and which lane
// cable (a union-find class of the modules that have an N) reaches each place.
struct CableWalk {
  enum class Kind : uint8_t { Pass, Group, Module, End };
  struct Dev {
    Kind kind = Kind::Pass;
    LaneSides sides;
    bool active = true, control = false, hidden = false;  // hidden: inside a module that has an N
    bool stereoOnly = false;                              // an End that takes a stereo signal (a stock device, an engine)
    uint32_t track = 0, parent = graph::kNone, set = graph::kNone;  // set: the union-find parent (modules)
    DeviceId id;
  };
  // A PLACE is where a signal is: a block (2k), a group's In side (2k) or its Out side (2k + 1). Each wire runs from a
  // place, or from a module's lane output, to a place, or to a module's lane input; anything else ends a cable.
  struct End {
    uint32_t place = graph::kNone, module = graph::kNone;
    bool none() const noexcept { return place == graph::kNone && module == graph::kNone; }
  };
  std::vector<Dev> devs;
  IdMap<uint32_t> indexOf;
  std::vector<End> src, dst;             // per wire (wiresOf order)
  std::vector<uint32_t> fromDev, toDev;  // per wire: its ends' devices (kNone: a track's source / a mixer / unknown)
  std::vector<uint32_t> cable;           // per place: a module of the lane cable there (kNone: none)

  uint32_t find(uint32_t m) const {
    while (devs[m].set != graph::kNone) m = devs[m].set;
    return m;
  }
  void unite(uint32_t a, uint32_t b) {
    a = find(a), b = find(b);
    if (a != b) devs[a].set = b;
  }
  // The class of the lane cable at a wire end (kNone: no lane cable).
  uint32_t classOf(const End& e) const {
    if (e.module != graph::kNone) return find(e.module);
    return e.place != graph::kNone && cable[e.place] != graph::kNone ? find(cable[e.place]) : graph::kNone;
  }

  explicit CableWalk(const Project& p) {
    forEachTrack(p, [&](const Track& t, const Track*) {
      const size_t first = devs.size();
      for (const DevicePtr& dp : t.devices) {
        const Device& d = *dp;
        Dev x;
        x.id = d.id;
        x.active = d.active;
        x.track = t.id.value;
        if (isGroupDevice(d)) {
          x.sides = laneSidesOf(p, d);
          x.kind = x.sides.any() ? Kind::Module : Kind::Group;
        } else if (isAtomDevice(d)) {
          const std::string_view atom = atomDeviceName(d);
          x.kind = atom == "pack" || atom == "channel" ? Kind::End : Kind::Pass;
        } else if (isValueDevice(d)) {
          x.control = true;
        } else if (isMetaDevice(d)) {
          const meta::Type* type = meta::findType(metaDeviceType(d));
          const bool inferred = type != nullptr && !type->outputs.empty() && type->outputs.front().width == graph::kWidthInfer;
          x.kind = inferred ? Kind::Pass : Kind::End;
          x.stereoOnly = !inferred;
        } else {
          x.kind = Kind::End;
          x.stereoOnly = true;
        }
        indexOf.emplace(d.id.value, static_cast<uint32_t>(devs.size()));
        devs.push_back(x);
      }
      for (size_t k = first; k < devs.size(); ++k)
        if (const DeviceId g = t.devices[k - first]->group; g.valid())
          if (const auto it = indexOf.find(g.value); it != indexOf.end()) devs[k].parent = it->second;
    });
    // Inside a module that has an N (at any depth): not part of the walk.
    for (Dev& d : devs)
      for (uint32_t g = d.parent, depth = 0; g != graph::kNone && depth < 64; g = devs[g].parent, ++depth)
        if (devs[g].kind == Kind::Module) {
          d.hidden = true;
          break;
        }
    const WireList& wires = wiresOf(p);
    const uint32_t nw = static_cast<uint32_t>(wires.size());
    src.resize(nw), dst.resize(nw);
    fromDev.assign(nw, graph::kNone), toDev.assign(nw, graph::kNone);
    std::vector<uint32_t> outBegin(devs.size() * 2 + 1, 0), outOf;
    for (uint32_t i = 0; i < nw; ++i) {
      const Wire& w = wires[i];
      if (!w.fromNoteSource() && !w.fromMixerOut() && w.from.valid())
        if (const auto it = indexOf.find(w.from.value); it != indexOf.end()) fromDev[i] = it->second;
      if (!w.toMixer() && w.to.valid())
        if (const auto it = indexOf.find(w.to.value); it != indexOf.end()) toDev[i] = it->second;
      End a, b;
      if (const uint32_t k = fromDev[i]; k != graph::kNone && !devs[k].hidden) {
        const Dev& f = devs[k];
        if (f.kind == Kind::Module) {
          if (w.port != kGroupInPort && f.sides.out) a.module = k;
        } else if (f.kind == Kind::Group) a.place = k * 2 + (w.port == kGroupInPort ? 0u : 1u);
        else if (f.kind == Kind::Pass) a.place = k * 2;
      }
      if (const uint32_t k = toDev[i]; k != graph::kNone && !devs[k].hidden) {
        const Dev& t = devs[k];
        const bool across = fromDev[i] != graph::kNone && devs[fromDev[i]].track != t.track;
        if (t.kind == Kind::Module) {
          if (w.param != kGroupOutPort && t.sides.in) b.module = k;
        } else if (t.kind == Kind::Group) b.place = k * 2 + (w.param == kGroupOutPort ? 1u : 0u);
        else if (t.kind == Kind::Pass && !(t.control && across)) b.place = k * 2;  // (across tracks a control gets one lane)
      }
      src[i] = a, dst[i] = b;
      if (a.place != graph::kNone && !b.none()) ++outBegin[a.place + 1];
    }
    for (size_t k = 1; k < outBegin.size(); ++k) outBegin[k] += outBegin[k - 1];
    outOf.resize(outBegin.back());
    {
      std::vector<uint32_t> fill(outBegin.begin(), outBegin.end() - 1);
      for (uint32_t i = 0; i < nw; ++i)
        if (src[i].place != graph::kNone && !dst[i].none()) outOf[fill[src[i].place]++] = i;
    }
    cable.assign(devs.size() * 2, graph::kNone);
    std::vector<uint32_t> todo;
    auto arrive = [&](const End& at, uint32_t m) {
      if (at.module != graph::kNone) unite(at.module, m);
      else if (cable[at.place] != graph::kNone) unite(cable[at.place], m);
      else {
        cable[at.place] = m;
        todo.push_back(at.place);
      }
    };
    for (uint32_t i = 0; i < nw; ++i)
      if (src[i].module != graph::kNone && !dst[i].none()) arrive(dst[i], src[i].module);
    while (!todo.empty()) {
      const uint32_t at = todo.back();
      todo.pop_back();
      for (uint32_t j = outBegin[at]; j < outBegin[at + 1]; ++j) arrive(dst[outOf[j]], cable[at]);
      // A switched-off group passes what reaches it.
      if (at % 2 == 0 && devs[at / 2].kind == Kind::Group && !devs[at / 2].active) arrive(End{at + 1, graph::kNone}, cable[at]);
    }
  }
};

}  // namespace

std::vector<DeviceId> laneCableModules(const Project& p, DeviceId module) {
  std::vector<DeviceId> result;
  const Device* asked = findDevice(p, module).device;
  if (asked == nullptr || !laneSidesOf(p, *asked).any()) return result;
  const CableWalk walk(p);
  const uint32_t mine = walk.find(walk.indexOf.at(module.value));
  for (uint32_t k = 0; k < walk.devs.size(); ++k)
    if (walk.devs[k].kind == CableWalk::Kind::Module && !walk.devs[k].hidden && walk.find(k) == mine) result.push_back(walk.devs[k].id);
  if (std::find(result.begin(), result.end(), module) == result.end()) result.push_back(module);  // (inside another module)
  std::sort(result.begin(), result.end());
  return result;
}

LaneCableEdges laneCableEdges(const Project& p, DeviceId module) {
  LaneCableEdges result;
  const Device* asked = findDevice(p, module).device;
  if (asked == nullptr || !laneSidesOf(p, *asked).any()) return result;
  const CableWalk walk(p);
  const uint32_t me = walk.indexOf.at(module.value);
  if (walk.devs[me].hidden) return result;
  const uint32_t mine = walk.find(me);
  std::vector<uint16_t> widths;
  (void)solve(p, {}, {}, nullptr, &widths);
  const WireList& wires = wiresOf(p);
  for (uint32_t i = 0; i < wires.size(); ++i) {
    const Wire& w = wires[i];
    const uint32_t from = walk.classOf(walk.src[i]), to = walk.classOf(walk.dst[i]);
    const uint32_t f = walk.fromDev[i], t = walk.toDev[i];
    if (to == mine && from == graph::kNone && !w.fromMixerOut()) {
      // Into the cable from outside it: a STEREO signal (a mono one joins the lanes as it is; a control takes one
      // channel), on the cable's own track.
      if (widths[i] != graph::kWidthStereo || t == graph::kNone || walk.devs[t].control) continue;
      if (f != graph::kNone && (walk.devs[f].hidden || walk.devs[f].track != walk.devs[t].track)) continue;
      result.in.push_back(w.id);
    } else if (from == mine && walk.dst[i].none()) {
      // Out of the cable into something that takes a stereo signal: a mixer, a stock device, a fixed-width engine.
      if (w.toMixer() || (t != graph::kNone && !walk.devs[t].hidden && walk.devs[t].stereoOnly)) result.out.push_back(w.id);
    }
  }
  return result;
}

}  // namespace pq::doc
