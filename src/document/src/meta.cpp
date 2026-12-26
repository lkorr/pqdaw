// Meta modules in the document (TMM.3): pq/document/meta.h.
#include "pq/document/meta.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/note_devices.h"

#include <algorithm>

#include "pq/graph/infer.h"
#include "pq/meta/registry.h"
#include "pq/meta/user_defaults.h"

namespace pq::doc {

std::string metaParamKey(DeviceId device, std::string_view path, std::string_view param) {
  return "dev" + std::to_string(device.value) + ":" + std::string(path) + "." + std::string(param);
}

double metaParamPosition(const Device& d, std::string_view path, const meta::Type& t, size_t i) {  // GU.1
  const meta::ParamSpec& s = t.params[i];
  const DeviceValue* v = nullptr;
  if (path.empty()) {
    v = d.param(s.name);
  } else if (const MetaInstance* inst = d.metaAt(path)) {
    v = inst->param(s.name);
  }
  return v != nullptr ? v->value : dsp::curvePosition(meta::paramCurve(s), s.def, 0.0);
}

dsp::Curve metaParamCurve(const Device& d, std::string_view path, const meta::Type& t, size_t i) {
  if (path.empty())
    if (const dsp::Curve* c = d.curve(t.params[i].name)) return *c;
  return meta::paramCurve(t.params[i]);
}

double metaParamValue(const Device& d, std::string_view path, const meta::Type& t, size_t i) {
  return dsp::evalCurve(metaParamCurve(d, path, t, i), metaParamPosition(d, path, t, i));
}

std::string metaParamBakedOnly(const Device& d, std::string_view param) {
  if (!isMetaDevice(d)) return {};
  const meta::Type* t = meta::findType(metaDeviceType(d));
  if (t == nullptr) return {};
  const int32_t i = t->paramIndex(param);
  if (i < 0 || !t->params[static_cast<size_t>(i)].bakeable) return {};
  if (t->liveBakeable) {  // TMM.8: live, unless the type's settings say otherwise (the Wavetable's Shape mode)
    if (t->bakedOnly == nullptr) return {};
    return t->bakedOnly(metaSettings(d, "", *t), static_cast<uint32_t>(i));
  }
  return "the " + std::string(t->name) + "'s " + std::string(t->params[static_cast<size_t>(i)].label) +
         " is baked into its table: it cannot be automated, wired or mapped to a macro yet";
}

std::vector<double> metaSettings(const Device& d, std::string_view path, const meta::Type& t) {
  std::vector<double> out(t.settings.size());
  const MetaInstance* inst = path.empty() ? nullptr : d.metaAt(path);
  for (size_t i = 0; i < t.settings.size(); ++i) {
    const DeviceValue* v = path.empty() ? d.setting(t.settings[i].name)
                           : inst != nullptr ? inst->setting(t.settings[i].name)
                                             : nullptr;
    out[i] = v != nullptr ? v->value : t.settings[i].def;
  }
  return out;
}

void sweepParams(const Project& p, const Device& d, const meta::Type& t, std::span<const uint8_t> wired,
                 std::span<uint8_t> modulated, const WiresByTarget* into) {
  if (t.sweep == nullptr || std::none_of(modulated.begin(), modulated.end(), [](uint8_t m) { return m != 0; })) return;
  std::vector<uint8_t> asked(modulated.begin(), modulated.end());
  for (uint8_t& m : asked) m = m != 0 ? meta::kParamControl : meta::kParamStatic;
  auto cable = [&](const Wire& w) {
    if (w.toMixer() || w.toRecordInput() || w.to != d.id) return;
    const int32_t i = t.paramIndex(w.param);
    if (i < 0 || static_cast<size_t>(i) >= asked.size() || asked[static_cast<size_t>(i)] != meta::kParamControl) return;
    if (!carriesControl(p, w, into)) asked[static_cast<size_t>(i)] = meta::kParamDriven;
  };
  if (into == nullptr) {
    for (const Wire& w : wiresOf(p)) cable(w);
  } else {
    for (const Wire* w : into->of(d.id)) cable(*w);
  }
  std::vector<double> values(t.params.size());
  for (size_t i = 0; i < values.size(); ++i) values[i] = metaParamValue(d, "", t, i);
  t.sweep(metaSettings(d, "", t), values, wired, asked);
  for (size_t i = 0; i < modulated.size(); ++i)
    if (asked[i] == meta::kParamSwept) modulated[i] = meta::kParamSwept;
}

bool sweepChanges(const Project& p, const Track& t, const Device& before, const Device& after) {
  const meta::Type* type = isMetaDevice(before) ? meta::findType(metaDeviceType(before)) : nullptr;
  if (type == nullptr || type->sweep == nullptr) return false;
  bool rest = false;  // (all the hook may ask of a static value: meta::Type::sweep)
  for (size_t i = 0; i < type->params.size() && !rest; ++i)
    rest = (metaParamValue(before, "", *type, i) == 0.0) != (metaParamValue(after, "", *type, i) == 0.0);
  if (!rest) return false;
  std::vector<uint8_t> driven(type->params.size(), 0), wired(type->inputs.size(), 0);
  for (const LanePtr& l : t.lanes)
    for (size_t i = 0; i < driven.size(); ++i)
      if (l->param == ParamRef::device(before.id, type->params[i].name)) driven[i] = 1;
  for (const Wire& w : wiresOf(p)) {
    if (w.toMixer() || w.toRecordInput() || w.to != before.id) continue;
    if (const int32_t i = type->paramIndex(w.param); i >= 0) driven[static_cast<size_t>(i)] = 1;
    if (const int32_t i = type->inputIndex(w.param); i >= 0) wired[static_cast<size_t>(i)] = 1;
  }
  std::vector<uint8_t> a = driven, b = driven;
  sweepParams(p, before, *type, wired, a);
  sweepParams(p, after, *type, wired, b);
  return a != b;
}

MetaInstance defaultMetaInstance(const meta::Type& t) {
  MetaInstance m;
  m.type = std::string(t.id);
  m.version = t.version;
  // VZ.1: the user's saved defaults for the type (a display module's SAVE DEFAULT), else the type's own.
  if (meta::DataPtr u = meta::userDefaultData(t.id); u != nullptr && (t.dataProblem == nullptr || t.dataProblem(*u).empty()))
    m.data = std::move(u);
  else if (t.defaultData != nullptr)
    m.data = t.defaultData();
  return m;
}

int32_t metaChainInput(const Device& d, const meta::Type& t) {
  (void)d;
  return t.chainInput >= 0 && static_cast<size_t>(t.chainInput) < t.inputs.size() ? t.chainInput : -1;
}

std::vector<ChainStage> chainStages(const Project& p, const std::vector<DevicePtr>& list, bool notes, bool voices, const MainPath* path) {
  std::vector<ChainStage> out;
  out.reserve(list.size());
  ChainSignal s = notes ? ChainSignal::Notes : ChainSignal::Audio;
  bool kept = false;  // a switched-off instrument came first: the notes go on to another instrument only
  const auto onPath = [&](const Device& d) { return path == nullptr || path->contains(d.id); };
  for (const DevicePtr& dp : list) {
    const Device& d = *dp;
    if (!d.active) {
      if (s == ChainSignal::Notes && !kept && !isNoteDevice(d) && onPath(d))
        if (const Track* t = findDevice(p, d.id).track) kept = keepsNotes(p, *t, d);
      continue;
    }
    if (kept && s == ChainSignal::Notes && !isNoteDevice(d) && onPath(d))
      if (const Track* t = findDevice(p, d.id).track; t == nullptr || !playsBehind(p, *t, d)) s = ChainSignal::Audio;
    ChainStage st;
    st.device = &d;
    const meta::Type* t = isMetaDevice(d) ? meta::findType(metaDeviceType(d)) : nullptr;
    if (!onPath(d)) {  // TX.all-free: off the main path: nothing reaches it from the flow
      st.offPath = true;
      st.in = ChainSignal::None;
      st.out = ChainSignal::Audio;
      out.push_back(st);
      continue;
    }
    if (t != nullptr) {
      st.input = metaChainInput(d, *t);
      st.in = st.input < 0 ? ChainSignal::None : s;
      st.out = st.in == ChainSignal::Notes || st.in == ChainSignal::Voices ? ChainSignal::Voices : ChainSignal::Audio;
      if (!voices && st.out == ChainSignal::Voices && st.in == ChainSignal::Voices) st.in = st.out = ChainSignal::Audio;
    } else if (const NoteDeviceType* nt = noteDeviceTypeOf(d)) {
      // AP.2 (note_devices.h): a device with DECLARED main signals gives `out` where its `in` reaches it (a note
      // device: Notes → Notes, the notes pass on to the next stage); fed anything else it changes nothing (what
      // reaches it passes on: the lowering dissolves it).
      st.in = s;
      st.out = s == nt->in ? nt->out : s;
    } else if (isGroupDevice(d)) {
      // TX.groups-fix1: a group passes on what reaches it — the notes or voices continue as voices through its terminals
      // (lower.h "Groups"); audio stays audio.
      st.in = s;
      // IG.1-2: an instrument group sums its voices at Out: what follows it hears audio.
      st.out = ChainSignal::Audio;
      if (!voices && st.out == ChainSignal::Voices && st.in == ChainSignal::Voices) st.in = st.out = ChainSignal::Audio;
    } else {
      st.in = s;
      st.out = ChainSignal::Audio;  // a stock instrument's voices are summed at its output; an effect's input is global
    }
    s = st.out;
    out.push_back(st);
  }
  return out;
}

std::vector<ChainStage> trackStages(const Project& p, const Track& t) { return trackStages(p, t, mainPath(p, t)); }

namespace {
// IG.1-2: the members of group `g` along its series — from its In terminal through each member's main output into the
// next member's chain input (a meta module's chain input by name, else kMainPort), as Ctrl+G and new tracks wire them.
std::vector<DevicePtr> groupSeries(const Project& p, const Track& t, DeviceId g, const std::span<const Wire* const>* own) {
  std::vector<DevicePtr> members;
  for (const DevicePtr& d : t.devices)
    if (d->group == g) members.push_back(d);
  std::vector<DevicePtr> out;
  DeviceId cur = g;
  std::string port(kGroupInPort);
  for (size_t guard = 0; guard < members.size(); ++guard) {
    const DevicePtr* next = nullptr;
    const auto follow = [&](const Wire& w) {  // true: `next` is found
      if (w.from != cur || w.fromNoteSource() || w.toMixer()) return false;
      // (GU.4: a nested group's main output by its name too — `y`, as Ctrl+G's chain links name it.)
      if (w.port != port && !(cur != g && w.port == kMainPort && port == "y")) return false;
      for (const DevicePtr& m : members) {
        if (m->id != w.to || std::find(out.begin(), out.end(), m) != out.end()) continue;
        const meta::Type* ty = isMetaDevice(*m) ? meta::findType(metaDeviceType(*m)) : nullptr;
        const int32_t ci = ty != nullptr ? metaChainInput(*m, *ty) : -1;
        if (w.param == kMainPort || (ci >= 0 && w.param == ty->inputs[static_cast<size_t>(ci)].name) ||
            (isGroupDevice(*m) && w.param == "x"))
          next = &m;
      }
      return next != nullptr;
    };
    if (own != nullptr) {
      for (const Wire* w : *own)
        if (follow(*w)) break;
    } else {
      for (const Wire& w : wiresOf(p))
        if (follow(w)) break;
    }
    if (next == nullptr) break;
    out.push_back(*next);
    cur = (*next)->id;
    const meta::Type* ty = isMetaDevice(**next) ? meta::findType(metaDeviceType(**next)) : nullptr;
    port = ty != nullptr && !ty->outputs.empty() ? std::string(ty->outputs.front().name)
           : isGroupDevice(**next)                  ? std::string("y")
                                                    : std::string(kMainPort);
  }
  return out;
}

std::vector<ChainStage> stagesOf(const Project& p, const Track& t, const MainPath& path, const std::span<const Wire* const>* wires) {
  std::vector<ChainStage> out = chainStages(p, flowOrder(t, path), t.kind == TrackKind::Midi, true, &path);
  // IG.1-2: a group on the path passes what reaches it to its series (an instrument group: the notes, per note); its
  // members follow, by its series (the others: off it).
  for (size_t i = 0, n = out.size(); i < n; ++i) {
    const ChainStage st = out[i];
    if (st.offPath || !isGroupDevice(*st.device)) continue;
    const std::vector<DevicePtr> series = groupSeries(p, t, st.device->id, wires);
    for (ChainStage m : chainStages(p, series, st.in == ChainSignal::Notes || st.in == ChainSignal::Voices)) out.push_back(m);
    for (const DevicePtr& d : t.devices)
      if (d->group == st.device->id && d->active && std::find(series.begin(), series.end(), d) == series.end()) {
        ChainStage m;
        m.device = d.get();
        m.offPath = true;
        m.in = ChainSignal::None;
        out.push_back(m);
      }
  }
  return out;
}
}  // namespace

std::vector<ChainStage> trackStages(const Project& p, const Track& t, const MainPath& path) { return stagesOf(p, t, path, nullptr); }
std::vector<ChainStage> trackStages(const Project& p, const Track& t, const MainPath& path, std::span<const Wire* const> wires) { return stagesOf(p, t, path, &wires); }

ChainSignal chainSignalAt(const Project& p, const std::vector<DevicePtr>& list, bool notes, uint32_t index, const Device* there) {
  const size_t at = std::min<size_t>(index, list.size());
  const std::vector<DevicePtr> before(list.begin(), list.begin() + static_cast<std::ptrdiff_t>(at));
  ChainSignal s = notes ? ChainSignal::Notes : ChainSignal::Audio;
  for (const ChainStage& st : chainStages(p, before, notes)) s = st.out;
  if (s != ChainSignal::Notes || (there != nullptr && isNoteDevice(*there))) return s;
  for (const DevicePtr& d : before)
    if (const Track* t = d->active || isNoteDevice(*d) ? nullptr : findDevice(p, d->id).track; t != nullptr && keepsNotes(p, *t, *d))
      return there != nullptr && playsBehind(p, *t, *there) ? s : ChainSignal::Audio;
  return s;
}

}  // namespace pq::doc
