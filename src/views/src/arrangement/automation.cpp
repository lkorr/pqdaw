// Automation (T3.15): parameter names, display scales and values; envelope evaluation for drawing.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <unordered_map>

#include "pq/views/arrangement/automation.h"
#include "pq/document/devices.h"
#include "pq/document/modules_eq.h"
#include "pq/document/pitch_resolve.h"
#include "pq/views/devices/device_model.h"
#include "pq/views/mixer/mixer.h"
#include "pq/tuning/mos_regions.h"

namespace pq::views {

namespace {

const doc::Track* trackOf(const doc::Project& p, uint32_t raw) noexcept { return doc::findTrackPtr(p, doc::TrackId{raw}); }

// Index of a return among the project's returns (its letter: 'A' + index), −1 if not a return.
int32_t returnIndex(const doc::Project& p, uint32_t raw) noexcept {
  for (size_t i = 0; i < p.returns.size(); ++i)
    if (p.returns[i]->id.value == raw) return static_cast<int32_t>(i);
  return -1;
}

std::string returnLetter(int32_t i) {
  if (i < 0) return "?";
  std::string s;
  int32_t n = i;
  do {
    s.insert(s.begin(), static_cast<char>('A' + n % 26));
    n = n / 26 - 1;
  } while (n >= 0);
  return s;
}

bool tuningParamFits(const doc::TuningDef& d, doc::ParamKind k) noexcept {
  switch (k) {
    case doc::ParamKind::TuningReference: return true;
    case doc::ParamKind::TuningEquave: return d.edo() != nullptr;
    case doc::ParamKind::MosGenerator:
    case doc::ParamKind::MosPeriod:
    case doc::ParamKind::MosStretch: return d.mos() != nullptr;
    default: return false;
  }
}

bool hasSends(doc::TrackKind k) noexcept {
  return k == doc::TrackKind::Midi || k == doc::TrackKind::Audio || k == doc::TrackKind::Group || k == doc::TrackKind::Return;
}

const char* tuningParamLabel(doc::ParamKind k) noexcept {
  switch (k) {
    case doc::ParamKind::TuningReference: return "Reference";
    case doc::ParamKind::TuningEquave: return "Equave";
    case doc::ParamKind::MosGenerator: return "Generator";
    case doc::ParamKind::MosPeriod: return "Period";
    case doc::ParamKind::MosStretch: return "Stretch";
    default: return "";
  }
}

// ---- GL.7: groove controls ----

const doc::GrooveSlot* grooveOf(const doc::Project& p, const doc::ParamRef& r) noexcept {
  return doc::isGrooveParamKind(r.kind) ? doc::findGroove(p, doc::GrooveId{r.owner}) : nullptr;
}

// The layer a groove param names in the groove's first section (its static value; nullptr: no section).
const doc::Groove* grooveLayerOf(const doc::Project& p, const doc::ParamRef& r) noexcept {
  const doc::GrooveSlot* g = grooveOf(p, r);
  if (g == nullptr || g->sections.empty() || r.target > 1) return nullptr;
  return &doc::grooveLayer(g->sections.front().groove, static_cast<doc::GrooveLayer>(r.target));
}

std::string grooveParamLabel(const doc::ParamRef& r) {
  std::string s = r.target == static_cast<uint32_t>(doc::GrooveLayer::Beat) ? "Beat " : "Bar ";
  switch (r.kind) {
    case doc::ParamKind::GrooveHardness: return s + "Hardness";
    case doc::ParamKind::GrooveSwing: return s + "Swing";
    case doc::ParamKind::GrooveMode: return s + "Mode";
    default: return s;
  }
}

// ---- T4.18: device params ----

// A device's name as its panel title shows it: its own name, else its block's (the library's description).
std::string deviceTitle(const doc::Device& d, const doc::DeviceLibrary* lib) {
  if (!d.name.empty()) return d.name;
  if (lib != nullptr)
    if (const doc::DeviceInfo* i = lib->infoOf(d)) return i->name;
  return d.patch;
}

devices::DisplayUnit unitOf(graph::Unit u) {
  switch (u) {
    case graph::Unit::Hz:
    case graph::Unit::kHz: return devices::DisplayUnit::Hz;
    case graph::Unit::dB: return devices::DisplayUnit::Db;
    case graph::Unit::percent: return devices::DisplayUnit::Percent;
    case graph::Unit::ms:
    case graph::Unit::s: return devices::DisplayUnit::Seconds;
    default: return devices::DisplayUnit::None;
  }
}

// What a device param's knob is (the panel's ParamInfo), from the library's description of the patch the device plays.
// False: no library, the device is gone, or its patch has no such param.
struct DevParam {
  const doc::Device* device = nullptr;
  devices::ParamInfo info;
};
bool deviceParam(const doc::Project& p, const doc::ParamRef& r, const doc::DeviceLibrary* lib, DevParam& out) {
  if (r.kind != doc::ParamKind::DeviceParam) return false;
  out.device = doc::findDevice(p, doc::DeviceId{r.owner}).device;
  if (out.device == nullptr) return false;
  devices::ParamInfo& pi = out.info;
  if (lib == nullptr) return false;
  const doc::DeviceInfo* info = lib->infoOf(*out.device);
  if (info == nullptr) return false;
  for (const doc::DeviceParamInfo& d : info->params) {
    if (doc::deviceParamHash(d.name) != r.target) continue;
    pi.name = d.name;
    pi.label = d.label.empty() ? d.name : d.label;
    pi.isBool = d.kind == graph::Kind::Bool;
    pi.def = d.defaultValue;
    pi.min = d.hasRange || pi.isBool ? d.min : std::min(0.0, d.defaultValue);
    pi.max = d.hasRange || pi.isBool ? d.max : std::max(1.0, d.defaultValue);
    pi.unit = unitOf(d.unit);
    pi.exp = d.exponential && pi.min > 0.0 && pi.max > 0.0;
    pi.steps = static_cast<int32_t>(d.steps);
    pi.declared = d.curve;  // GU.1: the knob's curve (the device's own, else the declared one)
    pi.curve = devices::storedCurve(pi, *out.device);
    return true;
  }
  return false;
}


// "<device>: <param>" / "<param>" for the device kinds (the short form drops the device).
std::string deviceKindName(const doc::Project& p, const doc::ParamRef& r, const doc::DeviceLibrary* lib, bool full) {
  switch (r.kind) {
    case doc::ParamKind::DeviceParam: {
      DevParam d;
      const bool known = deviceParam(p, r, lib, d);
      // BR22.H: a module's knob is a value block of its group: its own name and its module's ("Auto Filter: Frequency"),
      // not the block's one param ("value", "Frequency: value").
      if (known && doc::isValueDevice(*d.device) && d.info.name == doc::kValueParam) {
        const std::string title = deviceTitle(*d.device, lib);
        if (!full) return title;
        // The nearest module it is in, else the nearest group; and the outermost module, when that is another one (an EQ's
        // band: two EQs on a track both have a "Band 1").
        const doc::Device *up = nullptr, *outer = nullptr;
        for (const doc::Device* g = doc::findDevice(p, d.device->group).device; g != nullptr; g = doc::findDevice(p, g->group).device) {
          if (up == nullptr || (up->module.empty() && !g->module.empty())) up = g;
          if (!g->module.empty()) outer = g;
        }
        if (up == nullptr) return title;
        const std::string in = deviceTitle(*up, lib) + (up->setting(doc::kBandStrokesSetting) != nullptr ? " (Brush): " : ": ");
        return (outer != nullptr && outer != up ? deviceTitle(*outer, lib) + ", " : std::string()) + in + title;
      }
      const std::string label = known ? d.info.label : std::string("Parameter");
      return full && d.device != nullptr ? deviceTitle(*d.device, lib) + ": " + label : label;
    }
    case doc::ParamKind::WireAmount: {
      const doc::Wire* w = doc::findWire(p, doc::WireId{r.owner});
      if (w == nullptr) return "Modulation Amount";
      const doc::Device* from = doc::findDevice(p, w->from).device;
      const doc::Track* notes = w->fromNoteSource() ? doc::findTrackPtr(p, w->noteSource) : nullptr;  // TMM.10-fix2
      const std::string src = from != nullptr    ? deviceTitle(*from, lib)
                              : notes != nullptr ? notes->name + " Notes " + w->port
                                                 : std::string("Modulation");
      if (!full) return src + " Amount";
      DevParam d;
      const bool known = deviceParam(p, doc::ParamRef::device(w->to, w->param), lib, d);
      return src + " > " + (known ? d.info.label : w->param) + ": Amount";
    }
    default: return {};
  }
}

}  // namespace

// ---- parameters --------------------------------------------------------------------------------------------------

ParamDisplay paramDisplay(const doc::Project& p, const doc::ParamRef& r) noexcept {
  using S = ParamDisplay::Scale;
  switch (r.kind) {
    // T4.18: a device param in its knob's scale; a chain's volume as a fader, its pan and a wire's amount +-1. GU.1: a
    // device param's lane holds knob positions (the lane is the knob's travel; readouts go through its curve).
    case doc::ParamKind::DeviceParam: return {S::Linear, 0.0, 1.0};
    case doc::ParamKind::WireAmount: return {S::Linear, -1.0, 1.0};
    case doc::ParamKind::TrackVolume:
    case doc::ParamKind::TrackSend: return {S::Fader, doc::kMinVolumeDb, doc::kMaxVolumeDb};
    case doc::ParamKind::TrackPan: return {S::Linear, -1.0, 1.0};
    case doc::ParamKind::TrackMute:
    case doc::ParamKind::TrackSolo: return {S::Inverted, 0.0, 1.0};
    case doc::ParamKind::TuningReference: return {S::Log, 20.0, 20000.0};
    case doc::ParamKind::TuningEquave: return {S::Linear, 600.0, 2400.0};
    case doc::ParamKind::MosGenerator: {
      // bug-mos-sister: the MOS and its sister around the generator, collapsed – equalized – collapsed (tuning::
      // mosSisterSpan: 5L 2s and 2L 5s span 1\2 … 4\7 … 3\5), as the MOS circle's slider: a lane sweeps through both
      // and the tuning plays the sister past the equalized middle. The Farey neighbours of order n − 1 when g has no
      // n-note MOS; one period when the definition is unusable.
      const doc::TuningSlot* s = doc::findTuning(p, doc::TuningId{r.owner});
      const tuning::MosParams* m = s ? s->def.mos() : nullptr;
      if (!m || !(m->period > 0.0) || m->n < 2 || !std::isfinite(m->generator)) return {S::Linear, 0.0, 1200.0};
      if (const auto sp = tuning::mosSisterSpan(m->generator, m->n, m->period, m->region ? &*m->region : nullptr))
        return {S::Linear, sp->lowCents, sp->highCents};
      const double turns = std::floor(m->generator / m->period);
      const double x = m->generator / m->period - turns;  // in [0, 1)
      int64_t a = 0, b = 1, c = 1, d = 1;                 // a/b ≤ x ≤ c/d, Farey neighbours (Stern–Brocot descent)
      for (int i = 0; i < 4096; ++i) {
        const int64_t mn = a + c, md = b + d;
        if (md >= m->n) break;
        const double mid = static_cast<double>(mn) / static_cast<double>(md);
        if (x < mid) {
          c = mn;
          d = md;
        } else if (x > mid) {
          a = mn;
          b = md;
        } else {
          break;
        }
      }
      return {S::Linear, (turns + static_cast<double>(a) / static_cast<double>(b)) * m->period,
              (turns + static_cast<double>(c) / static_cast<double>(d)) * m->period};
    }
    case doc::ParamKind::MosPeriod: return {S::Linear, 600.0, 2400.0};
    case doc::ParamKind::MosStretch: return {S::Linear, -100.0, 100.0};
    // GL.7: the controls' travel (swing: the ± 100 % the fader offers; mode: the MOS's modes).
    case doc::ParamKind::GrooveHardness: return {S::Linear, -1.0, 1.0};
    case doc::ParamKind::GrooveSwing: return {S::Linear, -0.5, 0.5};
    case doc::ParamKind::GrooveMode: {
      const doc::Groove* g = grooveLayerOf(p, r);
      return {S::Linear, 0.0, static_cast<double>(std::max(1, g != nullptr ? doc::grooveModeCount(g->mos) - 1 : 1))};
    }
    default: break;
  }
  return {};
}

doc::ParamRange editRange(const doc::Project& p, const doc::ParamRef& r) noexcept {
  if (r.kind != doc::ParamKind::DeviceParam) return doc::paramRange(r);
  const ParamDisplay d = paramDisplay(p, r);
  return {d.lo, d.hi};
}

double displayNorm(const ParamDisplay& d, double v) noexcept {
  double n = 0.0;
  switch (d.scale) {
    case ParamDisplay::Scale::Linear: n = (v - d.lo) / (d.hi - d.lo); break;
    case ParamDisplay::Scale::Fader: n = volumeToFader(v); break;
    case ParamDisplay::Scale::Log: n = v > 0.0 ? std::log(v / d.lo) / std::log(d.hi / d.lo) : 0.0; break;
    case ParamDisplay::Scale::Inverted: n = 1.0 - (v - d.lo) / (d.hi - d.lo); break;
    case ParamDisplay::Scale::Db: n = v > 0.0 ? std::log(v / d.lo) / std::log(d.hi / d.lo) : 0.0; break;  // dB ~ log
  }
  return std::isfinite(n) ? std::clamp(n, 0.0, 1.0) : 0.0;
}

double displayValue(const ParamDisplay& d, double n) noexcept {
  n = std::isfinite(n) ? std::clamp(n, 0.0, 1.0) : 0.0;
  switch (d.scale) {
    case ParamDisplay::Scale::Linear: return d.lo + n * (d.hi - d.lo);
    case ParamDisplay::Scale::Fader: return faderToVolume(n);
    case ParamDisplay::Scale::Log: return d.lo * std::exp(n * std::log(d.hi / d.lo));
    case ParamDisplay::Scale::Inverted: return n >= 0.5 ? d.lo : d.hi;  // the activator is on or off
    case ParamDisplay::Scale::Db: return d.lo * std::exp(n * std::log(d.hi / d.lo));
  }
  return d.lo;
}

std::string paramName(const doc::Project& p, const doc::ParamRef& r, const doc::DeviceLibrary* lib) {
  if (doc::isDeviceParamKind(r.kind)) return deviceKindName(p, r, lib, true);  // T4.18
  switch (r.kind) {
    case doc::ParamKind::TrackVolume: return "Track Volume";
    case doc::ParamKind::TrackPan: return "Track Panning";
    case doc::ParamKind::TrackMute: return "Track Activator";
    case doc::ParamKind::TrackSolo: return "Solo";
    case doc::ParamKind::TrackSend: return "Send " + returnLetter(returnIndex(p, r.target));
    default: break;
  }
  if (doc::isGrooveParamKind(r.kind)) {  // GL.7
    const doc::GrooveSlot* g = grooveOf(p, r);
    return (g ? g->name : std::string("Groove")) + ": " + grooveParamLabel(r);
  }
  const doc::TuningSlot* s = doc::findTuning(p, doc::TuningId{r.owner});
  return (s ? s->name : std::string("Tuning")) + ": " + tuningParamLabel(r.kind);
}

std::string paramShortName(const doc::Project& p, const doc::ParamRef& r, const doc::DeviceLibrary* lib) {
  if (doc::isDeviceParamKind(r.kind)) return deviceKindName(p, r, lib, false);  // T4.18
  switch (r.kind) {
    case doc::ParamKind::TrackVolume: return "Volume";
    case doc::ParamKind::TrackPan: return "Pan";
    case doc::ParamKind::TrackMute: return "Activator";
    case doc::ParamKind::TrackSolo: return "Solo";
    case doc::ParamKind::TrackSend: return "Send " + returnLetter(returnIndex(p, r.target));
    default: break;
  }
  if (doc::isGrooveParamKind(r.kind)) return "Groove " + grooveParamLabel(r);  // GL.7
  const doc::TuningSlot* s = doc::findTuning(p, doc::TuningId{r.owner});
  return (s ? s->name : std::string("Tuning")) + " " + tuningParamLabel(r.kind);
}

std::string formatParamValue(const doc::ParamRef& r, double v) {
  char buf[48];
  switch (r.kind) {
    case doc::ParamKind::TrackVolume:
    case doc::ParamKind::TrackSend: return formatVolume(v) + " dB";
    case doc::ParamKind::TrackPan: return formatPan(v);
    case doc::ParamKind::TrackMute:
    case doc::ParamKind::TrackSolo: return v >= 0.5 ? "Off" : "On";
    case doc::ParamKind::TuningReference: std::snprintf(buf, sizeof buf, "%.1f Hz", v); return buf;
    case doc::ParamKind::DeviceParam: std::snprintf(buf, sizeof buf, "%.2f", v); return buf;  // T4.18: no library
    case doc::ParamKind::WireAmount: std::snprintf(buf, sizeof buf, "%.0f %%", v * 100.0); return buf;
    case doc::ParamKind::GrooveHardness: return "L:s " + doc::grooveHardnessLabel(static_cast<float>(v));  // GL.7
    case doc::ParamKind::GrooveSwing: std::snprintf(buf, sizeof buf, "%+.0f %%", doc::grooveSwingPercent(v)); return buf;
    case doc::ParamKind::GrooveMode: return "M" + std::to_string(std::lround(v) + 1);
    default: std::snprintf(buf, sizeof buf, "%.1f \xC2\xA2", v); return buf;  // cents: U+00A2
  }
}

std::string formatParamValue(const doc::Project& p, const doc::ParamRef& r, double v, const doc::DeviceLibrary* lib) {
  if (DevParam d; deviceParam(p, r, lib, d))  // GU.1: a knob position, shown as the value its curve gives
    return devices::formatValue(d.info, devices::fromPosition(d.info, v));
  return formatParamValue(r, v);
}

double currentParamValue(const doc::Project& p, const doc::ParamRef& r, const doc::DeviceLibrary* lib) noexcept {
  switch (r.kind) {  // T4.18
    case doc::ParamKind::DeviceParam: {
      DevParam d;
      if (!deviceParam(p, r, lib, d)) return 0.0;
      return devices::storedPosition(d.info, *d.device);  // GU.1: the lane's domain
    }
    case doc::ParamKind::WireAmount: {
      const doc::Wire* w = doc::findWire(p, doc::WireId{r.owner});
      return w != nullptr ? w->amount : 0.0;
    }
    case doc::ParamKind::GrooveHardness:  // GL.7: the first section's layer
    case doc::ParamKind::GrooveSwing:
    case doc::ParamKind::GrooveMode: {
      const doc::Groove* g = grooveLayerOf(p, r);
      if (g == nullptr) return 0.0;
      return r.kind == doc::ParamKind::GrooveHardness ? g->hardness
             : r.kind == doc::ParamKind::GrooveSwing  ? g->swing
                                                      : static_cast<double>(g->mos.rotation);
    }
    default: break;
  }
  if (doc::isTrackParam(r.kind)) {
    const doc::Track* t = trackOf(p, r.owner);
    if (!t) return 0.0;
    switch (r.kind) {
      case doc::ParamKind::TrackVolume: return t->mixer.volumeDb;
      case doc::ParamKind::TrackPan: return t->mixer.pan;
      case doc::ParamKind::TrackMute: return t->mixer.mute ? 1.0 : 0.0;
      case doc::ParamKind::TrackSolo: return t->mixer.solo ? 1.0 : 0.0;
      case doc::ParamKind::TrackSend:
        for (const doc::Send& s : t->mixer.sends)
          if (s.target.value == r.target) return s.levelDb;
        return doc::kMinVolumeDb;
      default: return 0.0;
    }
  }
  const doc::TuningSlot* s = doc::findTuning(p, doc::TuningId{r.owner});
  if (!s) return 0.0;
  switch (r.kind) {
    case doc::ParamKind::TuningReference: return s->def.referenceHz;
    case doc::ParamKind::TuningEquave: return s->def.edo() ? s->def.edo()->equaveCents() : 1200.0;
    case doc::ParamKind::MosGenerator: return s->def.mos() ? s->def.mos()->generator : 0.0;
    case doc::ParamKind::MosPeriod: return s->def.mos() ? s->def.mos()->period : 1200.0;
    case doc::ParamKind::MosStretch: return s->def.mos() ? s->def.mos()->octaveStretch : 0.0;
    default: return 0.0;
  }
}

bool drawnByBrush(const doc::Project& p, const doc::ParamRef& r) noexcept {
  if (r.kind != doc::ParamKind::DeviceParam) return false;
  const doc::DeviceLoc knob = doc::findDevice(p, doc::DeviceId{r.owner});
  const doc::Device* band = knob.device != nullptr ? doc::findDevice(p, knob.device->group).device : nullptr;
  return band != nullptr && band->setting(doc::kBandStrokesSetting) != nullptr;
}

bool paramValid(const doc::Project& p, const doc::ParamRef& r) noexcept {
  if (!doc::isAutomatable(r)) return false;
  if (doc::isDeviceParamKind(r.kind)) return doc::laneHome(p, r) != nullptr;  // T4.18: its device / chain / wire
  if (doc::isTrackParam(r.kind)) {
    const doc::Track* t = trackOf(p, r.owner);
    if (!t) return false;
    if (r.kind == doc::ParamKind::TrackMute) return t->kind != doc::TrackKind::Master;
    if (r.kind == doc::ParamKind::TrackSend) {
      const doc::Track* target = trackOf(p, r.target);
      return hasSends(t->kind) && target && target->kind == doc::TrackKind::Return && target->id != t->id;
    }
    return r.target == 0;
  }
  if (doc::isGrooveParamKind(r.kind)) return grooveOf(p, r) != nullptr && r.target <= 1;  // GL.7
  const doc::TuningSlot* s = doc::findTuning(p, doc::TuningId{r.owner});
  return s && r.target == 0 && tuningParamFits(s->def, r.kind);
}

LaneLookup findAutomationLane(const doc::Project& p, const doc::ParamRef& r) noexcept {
  LaneLookup out;
  // A track parameter's lane lives on its own track, a device's (T4.18) on the device's.
  if (doc::isTrackParam(r.kind) || doc::isDeviceParamKind(r.kind)) {
    if (const doc::Track* t = doc::isTrackParam(r.kind) ? trackOf(p, r.owner) : doc::laneHome(p, r))
      for (const doc::LanePtr& l : t->lanes)
        if (l->param == r) return {t->id, l.get()};
    return out;
  }
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    if (out.lane) return;
    for (const doc::LanePtr& l : t.lanes)
      if (l->param == r) {
        out = {t.id, l.get()};
        return;
      }
  });
  return out;
}

std::vector<ParamChoice> paramChoices(const doc::Project& p, const doc::Track& t, const doc::DeviceLibrary* lib) {
  std::vector<ParamChoice> out;
  auto add = [&](doc::ParamRef r, std::string group, std::string label) {
    const LaneLookup l = findAutomationLane(p, r);
    out.push_back({r, std::move(group), std::move(label), l.lane != nullptr, l.lane && l.owner != t.id});
  };
  add(doc::ParamRef::track(doc::ParamKind::TrackVolume, t.id), "Mixer", "Track Volume");
  add(doc::ParamRef::track(doc::ParamKind::TrackPan, t.id), "Mixer", "Track Panning");
  if (t.kind != doc::TrackKind::Master) add(doc::ParamRef::track(doc::ParamKind::TrackMute, t.id), "Mixer", "Track Activator");
  if (hasSends(t.kind))
    for (size_t i = 0; i < p.returns.size(); ++i)
      if (p.returns[i]->id != t.id)
        add(doc::ParamRef::track(doc::ParamKind::TrackSend, t.id, p.returns[i]->id), "Mixer",
            "Send " + returnLetter(static_cast<int32_t>(i)));
  if (p.tunings)
    for (const doc::TuningSlotPtr& s : *p.tunings)
      for (doc::ParamKind k : {doc::ParamKind::TuningReference, doc::ParamKind::TuningEquave, doc::ParamKind::MosGenerator,
                               doc::ParamKind::MosPeriod, doc::ParamKind::MosStretch})
        // T3.17-fix3: only a tuning with a signal (EDO, MOS) has a node a lane can drive (the model refuses others).
        if (doc::hasTuningSignal(s->def) && tuningParamFits(s->def, k)) add(doc::ParamRef::tuning(k, s->id), s->name, tuningParamLabel(k));
  // GL.7: the groove the track plays, per layer that is on (hardness and mode with a MOS), in its first section.
  if (const doc::GrooveSlot* g = doc::trackGroove(p, t.id); g != nullptr && !g->sections.empty())
    for (const doc::GrooveLayer layer : {doc::GrooveLayer::Bar, doc::GrooveLayer::Beat}) {
      const doc::Groove& gl = doc::grooveLayer(g->sections.front().groove, layer);
      if (gl.period < 2) continue;
      for (const doc::ParamKind k : {doc::ParamKind::GrooveHardness, doc::ParamKind::GrooveSwing, doc::ParamKind::GrooveMode}) {
        if (k != doc::ParamKind::GrooveSwing && !gl.mos.on()) continue;
        const doc::ParamRef r = doc::ParamRef::groove(k, g->id, layer);
        add(r, "Groove " + g->name, grooveParamLabel(r));
      }
    }
  // T4.18: the track's devices.
  // BR22.H: one group per module: its knobs are value blocks inside it, by their own names. An unnamed number inside a
  // module (a constant of its circuit) is offered only once it has a lane. BR22.L: a module inside a module (a synth's
  // filter, its envelopes) is part of the outer one's circuit: its knobs are in that one's entry, named after it.
  std::unordered_map<uint32_t, const doc::Device*> byId;
  if (lib != nullptr) doc::forEachDeviceIn(t.devices, [&](const doc::Device& d) { byId.emplace(d.id.value, &d); });
  struct Around {
    const doc::Device *outer = nullptr, *inner = nullptr;  // the modules round a block: the outermost, the nearest
  };
  auto modulesAround = [&](const doc::Device& d) {
    Around a;
    if (!d.module.empty()) a.inner = a.outer = &d;
    for (auto it = byId.find(d.group.value); it != byId.end(); it = byId.find(it->second->group.value))
      if (!it->second->module.empty()) {
        if (a.inner == nullptr) a.inner = it->second;
        a.outer = it->second;
      }
    return a;
  };
  std::vector<doc::DeviceId> mine;
  doc::forEachDeviceIn(t.devices, [&](const doc::Device& d) {
    mine.push_back(d.id);
    const std::string title = deviceTitle(d, lib);
    if (lib == nullptr) return;
    const graph::Patch* patch = lib->patchOf(d);
    if (patch == nullptr) return;
    const auto [mod, inner] = modulesAround(d);
    const std::string in = inner != mod && inner != nullptr ? deviceTitle(*inner, lib) + ": " : std::string();
    const doc::Device& head = mod != nullptr ? *mod : d;
    const std::string group = mod != nullptr ? deviceTitle(*mod, lib) : title;
    const bool value = doc::isValueDevice(d);
    for (const devices::ParamInfo& pi : devices::signatureOf(*patch).params) {
      if (pi.hidden) continue;
      const bool own = value && pi.name == doc::kValueParam;
      add(doc::ParamRef::device(d.id, pi.name), group, own ? in + title : mod == nullptr || inner == &d ? in + pi.label : in + title + ": " + pi.label);
      out.back().head = head.id;
      if (own && mod != nullptr && d.name.empty() && !out.back().automated) out.pop_back();
    }
  });
  std::sort(mine.begin(), mine.end());
  for (const doc::Wire& w : doc::wiresOf(p))
    if (w.depth() && std::binary_search(mine.begin(), mine.end(), w.to))  // MD.1: a Raw cable has no depth
      add(doc::ParamRef::wireAmount(w.id), "Modulation", deviceKindName(p, doc::ParamRef::wireAmount(w.id), lib, true));
  return out;
}

// ---- envelope polyline -------------------------------------------------------------------------------------------

void envelopeVertices(std::span<const doc::Breakpoint> pts, double fallback, double t0, double t1, double maxChordTicks,
                      std::vector<EnvelopeVertex>& out) {
  out.clear();
  if (!(t1 >= t0)) return;
  const size_t n = pts.size();
  if (n == 0) {
    out.push_back({t0, fallback});
    out.push_back({t1, fallback});
    return;
  }
  const double chord = maxChordTicks > 0.0 ? maxChordTicks : (t1 - t0);
  // i = the first point with tick > t0.
  size_t i = static_cast<size_t>(std::upper_bound(pts.begin(), pts.end(), t0,
                                                  [](double t, const doc::Breakpoint& b) { return t < static_cast<double>(b.tick); }) -
                                 pts.begin());
  out.push_back({t0, pq::evalAutomation(pts, t0, fallback)});
  // Points of a curved segment a → b strictly between `from` and `to` (from < to inside [a.tick, b.tick]).
  auto subdivide = [&](const doc::Breakpoint& a, const doc::Breakpoint& b, double from, double to) {
    if (std::abs(pq::kAutomationCurveK * static_cast<double>(a.curve)) < pq::kAutomationLinearK || b.tick <= a.tick) return;
    const double span = to - from;
    const auto steps = static_cast<int64_t>(std::ceil(span / chord));
    if (steps <= 1) return;
    const auto cap = std::min<int64_t>(steps, 4096);  // a chord of > span/4096 is still sub-pixel at any real width
    for (int64_t s = 1; s < cap; ++s) {
      const double t = from + span * static_cast<double>(s) / static_cast<double>(cap);
      out.push_back({t, pq::automationSegmentValue(a, b, t)});
    }
  };
  double prev = t0;
  for (; i < n && static_cast<double>(pts[i].tick) <= t1; ++i) {
    const doc::Breakpoint& b = pts[i];
    const auto tb = static_cast<double>(b.tick);
    if (i > 0 && tb > prev) subdivide(pts[i - 1], b, prev, tb);
    out.push_back({tb, b.value});  // the segment ends at this point's value; a second point on the tick is the jump
    prev = tb;
  }
  if (prev < t1) {
    if (i > 0 && i < n) {
      subdivide(pts[i - 1], pts[i], prev, t1);
      out.push_back({t1, pq::automationSegmentValue(pts[i - 1], pts[i], t1)});
    } else {
      out.push_back({t1, i == 0 ? static_cast<double>(pts.front().value) : static_cast<double>(pts.back().value)});
    }
  }
}

}  // namespace pq::views
