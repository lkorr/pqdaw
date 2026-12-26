// VP.4: plugin devices (pq/document/plugin_devices.h).
#include "pq/document/plugin_devices.h"

#include <algorithm>
#include <charconv>
#include <unordered_map>

#include "pq/graph/atoms.h"

namespace pq::doc {

bool isPluginDevicePatch(std::string_view patch) noexcept {
  return patch.size() > kPluginDevicePrefix.size() && patch.starts_with(kPluginDevicePrefix);
}
bool isPluginDevice(const Device& d) noexcept { return isPluginDevicePatch(d.patch); }

std::string pluginDevicePatch(std::string_view format, std::string_view uid) {
  return std::string(kPluginDevicePrefix) + std::string(format) + ":" + std::string(uid);
}

PluginPitchOut defaultPitchOut(const PluginRef& r) noexcept {
  return r.noteTuning && r.noteTuningVerified ? PluginPitchOut::Tuning : PluginPitchOut::Mpe;  // VP.13a (review M2)
}

PluginPitchOut pluginPitchOut(const Device& d) noexcept {
  if (const DeviceValue* v = d.setting(kPluginPitchOutSetting))
    if (v->value == 1.0 || v->value == 2.0 || v->value == 3.0 || v->value == 4.0) return static_cast<PluginPitchOut>(static_cast<int>(v->value));
  return d.plugin ? defaultPitchOut(*d.plugin) : PluginPitchOut::Mpe;
}

Status checkPluginPitchOut(const Device& d, double value) {
  auto bad = [](std::string m) { return Status(Error{ErrorCode::InvalidArgument, std::move(m), {}}); };
  if (d.kind != DeviceKind::Instrument) return bad("only an instrument plugin has a pitch out");
  if (value != 1.0 && value != 2.0 && value != 3.0 && value != 4.0)
    return bad("a plugin's pitch out is 1 (MPE), 2 (Tuning), 3 (Raw) or 4 (MTS-ESP)");
  if (value == 2.0 && !(d.plugin && d.plugin->noteTuning)) return bad("this plugin takes no tuning expression (use MPE)");
  return Ok{};
}

std::string pluginParamName(uint32_t id) { return "p" + std::to_string(id); }

std::optional<uint32_t> pluginParamId(std::string_view name) noexcept {
  if (name.size() < 2 || name[0] != 'p') return std::nullopt;
  uint32_t v = 0;
  const char* b = name.data() + 1;
  const char* e = name.data() + name.size();
  const auto r = std::from_chars(b, e, v);
  if (r.ec != std::errc{} || r.ptr != e) return std::nullopt;
  if (name.size() > 2 && name[1] == '0') return std::nullopt;  // one spelling per id
  return v;
}

Device makePluginDevice(PluginRef ref, bool instrument) {
  Device d;
  d.patch = pluginDevicePatch(ref.format, ref.uid);
  d.kind = instrument ? DeviceKind::Instrument : DeviceKind::AudioEffect;
  d.plugin = std::make_shared<const PluginRef>(std::move(ref));
  return d;
}

namespace {
std::vector<const Wire*> cablesInto(const Project& p, const Device& d) {
  std::vector<const Wire*> into;
  for (const Wire& w : wiresOf(p))
    if (w.to == d.id) into.push_back(&w);
  return into;
}
}  // namespace

std::vector<uint32_t> exposedPluginParams(const Project& p, const Track& t, const Device& d) { return exposedPluginParams(p, t, d, cablesInto(p, d)); }
std::vector<uint32_t> pluginStripParams(const Project& p, const Track& t, const Device& d) {
  return d.plugin ? pluginStripParams(p, t, d, cablesInto(p, d)) : std::vector<uint32_t>();
}

std::vector<uint32_t> exposedPluginParams(const Project& p, const Track& t, const Device& d, std::span<const Wire* const> into) {
  std::vector<uint32_t> ids;
  auto add = [&](std::string_view name) {
    if (const auto id = pluginParamId(name)) ids.push_back(*id);
  };
  for (const DeviceValue& v : d.params) add(v.name);
  for (const LanePtr& l : t.lanes)
    if (l->param.kind == ParamKind::DeviceParam && l->param.owner == d.id.value) add(l->paramName);
  for (const Wire* w : into)
    if (w->to == d.id && !w->toMixer()) add(w->param);
  for (const ControlMapping& m : controlMappingsOf(p))
    if (m.target.kind == ParamKind::DeviceParam && m.target.owner == d.id.value) add(m.param);
  std::sort(ids.begin(), ids.end());
  ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
  // Only params the plugin has (a stale value of a param a newer version dropped plays nothing).
  if (d.plugin)
    ids.erase(std::remove_if(ids.begin(), ids.end(), [&](uint32_t id) { return d.plugin->param(id) == nullptr; }), ids.end());
  if (ids.size() > kMaxExposedPluginParams) ids.resize(kMaxExposedPluginParams);
  return ids;
}

std::vector<uint32_t> pluginStripParams(const Project& p, const Track& t, const Device& d, std::span<const Wire* const> into) {
  std::vector<uint32_t> out;
  if (!d.plugin) return out;
  for (const uint32_t id : d.configured)
    if (d.plugin->param(id) != nullptr && std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
  std::vector<uint32_t> more;
  auto add = [&](std::string_view name) {
    if (const auto id = pluginParamId(name); id && d.plugin->param(*id) != nullptr) more.push_back(*id);
  };
  for (const LanePtr& l : t.lanes)
    if (l->param.kind == ParamKind::DeviceParam && l->param.owner == d.id.value) add(l->paramName);
  for (const Wire* w : into)
    if (w->to == d.id && !w->toMixer()) add(w->param);
  for (const ControlMapping& m : controlMappingsOf(p))
    if (m.target.kind == ParamKind::DeviceParam && m.target.owner == d.id.value) add(m.param);
  std::sort(more.begin(), more.end());
  more.erase(std::unique(more.begin(), more.end()), more.end());
  for (const uint32_t id : more)
    if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(id);
  return out;
}

Project withPluginStates(const Project& p, std::span<const std::pair<DeviceId, std::string>> states) {
  if (states.empty()) return p;
  auto stateOf = [&](DeviceId id) -> const std::string* {
    for (const auto& [d, s] : states)
      if (d == id) return &s;
    return nullptr;
  };
  struct Walk {
    decltype(stateOf)& of;
    TrackPtr operator()(const TrackPtr& tp) const {
      bool changed = false;
      std::vector<DevicePtr> devices = tp->devices;
      for (DevicePtr& d : devices)
        if (d->plugin)
          if (const std::string* s = of(d->id); s != nullptr && *s != d->plugin->state) {
            auto nd = std::make_shared<Device>(*d);
            auto ref = std::make_shared<PluginRef>(*d->plugin);
            ref->state = *s;
            nd->plugin = std::move(ref);
            d = std::move(nd);
            changed = true;
          }
      std::vector<TrackPtr> children = tp->children;
      for (TrackPtr& c : children)
        if (TrackPtr n = (*this)(c); n != c) {
          c = std::move(n);
          changed = true;
        }
      if (!changed) return tp;
      auto nt = std::make_shared<Track>(*tp);
      nt->devices = std::move(devices);
      nt->children = std::move(children);
      return nt;
    }
  } walk{stateOf};
  Project q = p;
  for (TrackPtr& t : q.tracks) t = walk(t);
  for (TrackPtr& t : q.returns) t = walk(t);  // AU.2: a plugin on a return or the master keeps its state too
  if (q.master) q.master = walk(q.master);
  return q;
}

namespace {

uint64_t mix(uint64_t h, uint64_t v) noexcept {
  h ^= v + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
  return h;
}

}  // namespace

graph::Patch pluginCalleePatch(const Device& d, std::span<const uint32_t> exposed, uint32_t slot, uint32_t latency) {
  const bool effect = d.kind != DeviceKind::Instrument;
  const bool sidechain = d.plugin != nullptr && d.plugin->sidechainIn > 0 && effect;
  // Each exposed param's description (null: the plugin has none). A library's entry exposes all of a plugin's thousands of
  // params: by id then, the first of an id as PluginRef::param finds it.
  std::vector<const PluginParamRef*> refs(exposed.size(), nullptr);
  if (d.plugin != nullptr) {
    constexpr size_t kFew = 8;
    std::unordered_map<uint32_t, const PluginParamRef*> byId;
    if (exposed.size() > kFew) {
      byId.reserve(d.plugin->params.size());
      for (const PluginParamRef& x : d.plugin->params) byId.emplace(x.id, &x);
    }
    for (size_t k = 0; k < exposed.size(); ++k) {
      if (exposed.size() <= kFew) {
        refs[k] = d.plugin->param(exposed[k]);
      } else if (const auto it = byId.find(exposed[k]); it != byId.end()) {
        refs[k] = it->second;
      }
    }
  }
  uint64_t h = mix(0, slot);
  h = mix(h, latency);
  h = mix(h, effect ? 1u : 2u);
  h = mix(h, sidechain ? 1u : 0u);
  for (size_t k = 0; k < exposed.size(); ++k) {
    h = mix(h, exposed[k]);
    const PluginParamRef* pr = refs[k];
    h = mix(h, pr != nullptr ? std::hash<double>{}(pr->defaultValue) : 0u);
    h = mix(h, pr != nullptr ? static_cast<uint64_t>(pr->steps) : 0u);
  }
  char hex[17];
  std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
  graph::Patch p("plugin__d" + std::to_string(d.id.value) + "__" + hex);
  constexpr graph::PortType kStereo =
      graph::portType(graph::Kind::Real, graph::Rate::Audio, graph::Poly::Global, graph::kWidthStereo);
  std::vector<graph::NodeId> ids;
  uint32_t next = 1;
  auto id = [&] { ids.push_back(graph::NodeId{next++}); };
  const graph::NodeIndex x = effect ? p.addInput("x", kStereo) : graph::kNone;
  if (x != graph::kNone) id();
  const graph::NodeIndex sc = sidechain ? p.addInput("sc", kStereo) : graph::kNone;
  if (sc != graph::kNone) id();
  const auto n = static_cast<uint16_t>(exposed.size() * 3);
  const graph::NodeIndex atom = p.addAtom(graph::atomId("plugin"), n);
  id();
  const graph::NodeIndex y = p.addOutput("y", kStereo);
  id();
  auto konst = [&](double v, uint16_t input) {
    const graph::NodeIndex c = p.addConst(graph::Constant::real(v));
    id();
    p.connect(c, atom, input);
  };
  konst(slot == kNoPluginSlot ? 4294967295.0 : static_cast<double>(slot), 0);
  konst(static_cast<double>(latency), 1);
  if (x != graph::kNone) p.connect(x, atom, 2);
  if (sc != graph::kNone) p.connect(sc, atom, 3);
  for (size_t k = 0; k < exposed.size(); ++k) {
    const uint32_t pid = exposed[k];
    const auto in = static_cast<uint16_t>(4 + 3 * k);
    konst(static_cast<double>(pid >> 16), in);
    konst(static_cast<double>(pid & 0xFFFFu), static_cast<uint16_t>(in + 1));
    graph::ParamDecl decl;
    const PluginParamRef* pr = refs[k];
    decl.defaultValue = graph::Constant::real(pr != nullptr ? std::clamp(pr->defaultValue, 0.0, 1.0) : 0.0);
    decl.hasRange = true;
    decl.rangeMin = graph::Constant::real(0.0);
    decl.rangeMax = graph::Constant::real(1.0);
    if (pr != nullptr && !pr->name.empty())
      decl.attrs.push_back(graph::Attr{"label", {graph::AttrArg{"", graph::AttrValue::string(pr->name)}}});
    // (No @steps: a stepped param's value stays normalised, the plugin quantises it; @steps would make it an integer.)
    const graph::NodeIndex pn = p.addParam(pluginParamName(pid), std::move(decl));
    id();
    p.connect(pn, atom, static_cast<uint16_t>(in + 2));
  }
  p.connect(atom, y, 0);
  (void)p.setNodeIds(ids);
  return p;
}

}  // namespace pq::doc
