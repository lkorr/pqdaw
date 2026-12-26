#include "pq/document/wire_depth.h"

#include <algorithm>
#include <cmath>
#include <optional>
#include <string_view>
#include <vector>

#include "pq/document/instrument_groups.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/note_devices.h"
#include "pq/meta/registry.h"
#include "pq/meta/type.h"

namespace pq::doc {

namespace {
constexpr uint32_t kMaxFollow = 16;  // nested groups followed (kMaxGroupDepth)

// MD.5: how many blocks one range may visit (an atom's range reads its inputs': a tree).
constexpr uint32_t kMaxVisits = 48;

struct Follow {
  const Project& p;
  uint32_t visits = 0;
  // BR25.E (rangeFromSound): the block sound reaches at its main input, that input's name (a group: its In terminal), and
  // whether it runs per voice. Not set: the declared range alone.
  DeviceId sounding = {};
  std::string soundIn = {};
  bool voices = true;
  bool* voicesAsked = nullptr;
  const IdMap<const Device*>* byId = nullptr;  // SS.8b: every block of `p` (none: looked for)

  const Device* dev(DeviceId id) const {
    if (byId == nullptr) return findDevice(p, id).device;
    const auto it = byId->find(id.value);
    return it != byId->end() ? it->second : nullptr;
  }

  std::optional<SourceRange> output(DeviceId id, std::string_view port, uint32_t depth);

  // What input `name` of block `id` reads: the one cable into it that delivers (BR22.C: not a normal another cable
  // replaced), followed; none or several: unknown. `control`: whether that cable comes from a value block (a knob).
  std::optional<SourceRange> input(DeviceId id, std::string_view name, uint32_t depth, bool* control = nullptr) {
    if (sounding.valid() && id == sounding && name == soundIn) return SourceRange{};
    const Wire* only = nullptr;
    for (const Wire& w : wiresOf(p)) {
      if (w.toMixer() || w.toRecordInput() || w.to != id || w.param != name || normalOverridden(p, w)) continue;
      if (only != nullptr) return std::nullopt;
      only = &w;
    }
    if (only == nullptr || only->fromMixerOut() || !only->raw()) return std::nullopt;
    if (only->fromNoteSource()) return note(*only);
    if (control != nullptr)
      if (const Device* s = dev(only->from)) *control = isValueDevice(*s);
    return output(only->from, only->port, depth + 1);
  }

  // BR22.C: a note cable into a signal input: its output's range; the notes themselves are read there as their Hz.
  static std::optional<SourceRange> note(const Wire& w) {
    if (w.port.empty()) return pitchRange();
    const NoteOutput* o = findNoteOutput(w.port);
    if (o == nullptr) return std::nullopt;
    return o->pitch ? pitchRange() : SourceRange{0.0, 1.0};
  }

  // What a BOUND input `name` of block `id` (a clip's lo / hi) can be: a value block's curve range as it is (a constant:
  // lo == hi, which `output` calls unknown); anything else: unknown.
  std::optional<SourceRange> bound(DeviceId id, std::string_view name) {
    const Wire* only = nullptr;
    for (const Wire& w : wiresOf(p)) {
      if (w.toMixer() || w.toRecordInput() || w.to != id || w.param != name) continue;
      if (only != nullptr) return std::nullopt;
      only = &w;
    }
    if (only == nullptr || only->fromNoteSource() || only->fromMixerOut() || !only->raw()) return std::nullopt;
    const Device* s = dev(only->from);
    const dsp::Curve* c = s != nullptr && isValueDevice(*s) ? s->curve(kValueParam) : nullptr;
    if (c == nullptr || !std::isfinite(c->min) || !std::isfinite(c->max)) return std::nullopt;
    return SourceRange{std::min(c->min, c->max), std::max(c->min, c->max)};
  }

  // MD.5: an ATOM block's output where the atom bounds it (the Phase Accumulator's Out is amp · frac(phasor + phase):
  // 0 … 1, a unipolar source — it was ±1, so its ring showed both ways at half the span). Unknown: nullopt (±1).
  std::optional<SourceRange> atom(const Device& d, uint32_t depth) {
    const std::string_view a = std::string_view(d.patch).substr(kAtomDevicePrefix.size());
    auto in = [&](std::string_view name) { return input(d.id, name, depth); };
    auto hull = [](double a0, double a1, double a2, double a3) {
      return SourceRange{std::min(std::min(a0, a1), std::min(a2, a3)), std::max(std::max(a0, a1), std::max(a2, a3))};
    };
    // (TD.1: transient's amount and bang are 0 … 1.)
    if (a == "phasor" || a == "frac" || a == "gate_to_real" || a == "transient") return SourceRange{0.0, 1.0};
    if (a == "lead" || a == "latency") return in("x");  // MX.5: x as it is (a lookahead's lead; a delay)
    if (a == "abs") {
      const std::optional<SourceRange> x = in("x");
      return SourceRange{0.0, x ? std::max(std::fabs(x->lo), std::fabs(x->hi)) : 1.0};
    }
    if (a == "clip") {  // EF.1: clip(x, lo, hi) between two constants or knobs (value blocks: lo's least, hi's most)
      const std::optional<SourceRange> lo = bound(d.id, "lo"), hi = bound(d.id, "hi");
      if (!lo || !hi) return std::nullopt;
      return SourceRange{lo->lo, hi->hi};
    }
    if (a == "neg") {
      const std::optional<SourceRange> x = in("x");
      if (!x) return std::nullopt;
      return SourceRange{-x->hi, -x->lo};
    }
    if (a == "mul" || a == "add" || a == "sub" || a == "min" || a == "max") {
      bool knobA = false, knobB = false;
      const std::optional<SourceRange> x = input(d.id, "a", depth, &knobA);
      const std::optional<SourceRange> y = x ? input(d.id, "b", depth, &knobB) : std::nullopt;
      if (!x || !y) return std::nullopt;
      // A signal times a KNOB (a level: the Phase Accumulator's Amplitude, 0 … 4) keeps the signal's natural range —
      // the knob is the user's own scaling, as a depth is; its whole travel is not where the output goes.
      if (a == "mul" && knobA != knobB) return knobA ? *y : *x;
      if (a == "mul") return hull(x->lo * y->lo, x->lo * y->hi, x->hi * y->lo, x->hi * y->hi);
      if (a == "add") return SourceRange{x->lo + y->lo, x->hi + y->hi};
      if (a == "sub") return SourceRange{x->lo - y->hi, x->hi - y->lo};
      if (a == "min") return SourceRange{std::min(x->lo, y->lo), std::min(x->hi, y->hi)};
      return SourceRange{std::max(x->lo, y->lo), std::max(x->hi, y->hi)};
    }
    return std::nullopt;
  }

  // BR25.E: engine `d` of type `t`, whose output is declared `out`, with what its inputs say (wire_depth.h rangeFromSound).
  std::optional<SourceRange> engine(const Device& d, const meta::Type& t, SourceRange out, uint32_t depth) {
    const int32_t main = metaChainInput(d, t);
    const auto isMain = [&](size_t i) { return main >= 0 && i == static_cast<size_t>(main); };
    const auto into = [&](size_t i, const Wire& w) {
      return !w.toMixer() && !w.toRecordInput() && w.to == d.id && (w.param == t.inputs[i].name || (isMain(i) && w.param.empty()));
    };
    for (size_t i = 0; i < t.inputs.size(); ++i) {
      const meta::InputDefault def = t.inputs[i].def;
      if (def != meta::InputDefault::VoiceGate && !(def == meta::InputDefault::One && isMain(i))) continue;
      const Wire* only = nullptr;
      size_t cables = 0;
      for (const Wire& w : wiresOf(p))
        if (into(i, w) && !normalOverridden(p, w)) only = &w, ++cables;
      if (def == meta::InputDefault::VoiceGate) {
        if (cables == 0 && voicesAsked != nullptr) *voicesAsked = true;
        if (!voices && cables == 0) return SourceRange{0.0, 0.0};
        continue;
      }
      SourceRange in;  // (several cables, or one that cannot be told: sound)
      if (d.id != sounding) {
        if (cables == 0) continue;
        if (cables == 1 && !only->fromMixerOut() && only->raw())
          if (const std::optional<SourceRange> r = only->fromNoteSource() ? note(*only) : output(only->from, only->port, depth + 1)) in = *r;
      }
      out = SourceRange{std::min({in.lo * out.lo, in.lo * out.hi, in.hi * out.lo, in.hi * out.hi}),
                        std::max({in.lo * out.lo, in.lo * out.hi, in.hi * out.lo, in.hi * out.hi})};
    }
    return out;
  }
};

std::optional<SourceRange> Follow::output(DeviceId id, std::string_view port, uint32_t depth) {
  const Device* d = dev(id);
  if (d == nullptr || depth > kMaxFollow || ++visits > kMaxVisits) return std::nullopt;
  if (isValueDevice(*d)) {  // its curve's range (declared: linear 0 … 1)
    if (const dsp::Curve* c = d->curve(kValueParam)) {
      const double lo = std::min(c->min, c->max), hi = std::max(c->min, c->max);
      if (std::isfinite(lo) && std::isfinite(hi) && hi > lo) return SourceRange{lo, hi};
      return std::nullopt;
    }
    return SourceRange{0.0, 1.0};
  }
  if (isGroupDevice(*d)) {
    // Its In terminal: whatever reaches the group — BR.AL: an instrument group's is the note (a knob reads its Hz).
    // BR22.C: any other group's (a VCA's): what its one main cable brings, so the note's Hz through it is still a pitch.
    if (port == kGroupInPort) {
      if (id == sounding) return SourceRange{};
      if (depth == 0 && isInstrumentGroup(p, id)) return pitchRange();
      const Wire* only = nullptr;
      for (const Wire& w : wiresOf(p)) {
        if (w.toMixer() || w.toRecordInput() || w.to != id || !(w.param == kMainPort || w.param == "x") || normalOverridden(p, w)) continue;
        if (only != nullptr) return std::nullopt;
        only = &w;
      }
      if (only == nullptr || only->fromMixerOut() || !only->raw()) return std::nullopt;
      if (only->fromNoteSource()) return note(*only);
      if (const Device* s = dev(only->from); s != nullptr && isNoteDevice(*s)) return pitchRange();
      return output(only->from, only->port, depth + 1);
    }
    // Its main output is what reaches its Out terminal: followed when exactly one cable does.
    const Wire* only = nullptr;
    for (const Wire& w : wiresOf(p)) {
      if (w.toMixer() || w.toRecordInput() || w.to != id || w.param != kGroupOutPort) continue;
      if (only != nullptr) return std::nullopt;
      only = &w;
    }
    if (only == nullptr || only->fromNoteSource() || only->fromMixerOut()) return std::nullopt;
    return output(only->from, only->port, depth + 1);
  }
  if (isMetaDevice(*d)) {
    const meta::Type* t = meta::findType(metaDeviceType(*d));
    if (t == nullptr || t->outputs.empty()) return std::nullopt;
    const meta::OutputSpec* o = &t->outputs.front();
    for (const meta::OutputSpec& x : t->outputs)
      if (x.name == port) o = &x;
    if (sounding.valid()) return engine(*d, *t, SourceRange{o->lo, o->hi}, depth);
    return SourceRange{o->lo, o->hi};
  }
  if (isAtomDevice(*d)) return atom(*d, depth);
  return std::nullopt;
}

SourceRange deviceOutput(const Project& p, DeviceId id, std::string_view port, const IdMap<const Device*>* byId) {
  Follow f{p};
  f.byId = byId;
  const std::optional<SourceRange> r = f.output(id, port, 0);
  // (a degenerate or unbounded result: ±1, as an unknown one)
  if (!r || !(std::isfinite(r->lo) && std::isfinite(r->hi) && r->hi > r->lo)) return {};
  return *r;
}
}  // namespace

SourceRange declaredRange(const Project& p, const Wire& w, const IdMap<const Device*>* byId) {
  if (w.fromMixerOut()) return {};
  if (w.fromNoteSource()) {
    const NoteOutput* o = w.port.empty() ? nullptr : findNoteOutput(w.port);
    if (o == nullptr) return {};
    return o->pitch ? pitchRange() : SourceRange{0.0, 1.0};
  }
  return deviceOutput(p, w.from, w.port, byId);
}

std::optional<SourceRange> rangeFromSound(const Project& p, DeviceId d, bool voices, bool* asked) {
  const Device* dev = findDevice(p, d).device;
  if (dev == nullptr) return std::nullopt;
  Follow f{p};
  f.sounding = d;
  f.soundIn = builtinMainPorts(*dev).in;
  f.voices = voices;
  f.voicesAsked = asked;
  return f.output(d, {}, 0);
}

SourceRange pitchRange() noexcept {
  SourceRange r{kPitchCentreHz * std::exp2(-kPitchOctaves), kPitchCentreHz * std::exp2(kPitchOctaves)};
  r.pitch = true;
  return r;
}

DepthMap depthMap(const SourceRange& r, bool bipolar) noexcept {
  if (r.pitch) {  // BR.AL: in cents from middle C, the range ±1200 · kPitchOctaves
    const double span = 1200.0 * kPitchOctaves;
    if (!bipolar) return {0.5 / span, 0.5};  // [−span, span] → [0, 1]
    return {1.0 / span, 0.0};                // → [−1, 1]
  }
  double lo = r.lo, hi = r.hi;
  if (!(std::isfinite(lo) && std::isfinite(hi) && hi > lo)) lo = -1.0, hi = 1.0;
  const double k = 1.0 / (hi - lo);
  if (!bipolar) return {k, -lo * k};               // [lo, hi] → [0, 1]
  return {2.0 * k, -2.0 * lo * k - 1.0};           // [lo, hi] → [−1, 1]
}

bool knobTarget(const Project& p, const Wire& w) {
  if (w.chain || w.toMixer() || w.toRecordInput() || w.fromMixerOut() || w.param.empty()) return false;  // (a main input)
  const Device* d = findDevice(p, w.to).device;
  if (d == nullptr || isGroupDevice(*d) || isAtomDevice(*d)) return false;  // terminals, atom inputs: inputs
  if (isValueDevice(*d)) return w.param == kValueParam;
  if (isMetaDevice(*d))
    if (const meta::Type* t = meta::findType(metaDeviceType(*d))) return t->inputIndex(w.param) < 0;
  return true;  // a patch's or a plugin's param (an input of a user patch: the lowering adds it raw)
}

bool carriesNoteHz(const Project& p, const Wire& w) {
  if (w.fromNoteSource()) {
    const NoteOutput* o = w.port.empty() ? nullptr : findNoteOutput(w.port);
    return o != nullptr && o->pitch;
  }
  if (w.fromMixerOut()) return false;
  // Upstream over signal paths, every block visited once (a Matrix holds ~100 blocks).
  std::vector<uint64_t> seen;
  auto hz = [&](auto&& self, DeviceId id, std::string_view port) -> bool {
    const uint64_t key = (uint64_t{id.value} << 1) | (port == kGroupInPort ? 1u : 0u);
    if (std::find(seen.begin(), seen.end(), key) != seen.end() || seen.size() > 1024) return false;
    seen.push_back(key);
    const Device* d = findDevice(p, id).device;
    if (d == nullptr) return false;
    const bool group = isGroupDevice(*d);
    if (!group && !isAtomDevice(*d)) return false;  // a knob, an engine, a plugin: not the note's Hz passed on
    if (group && port == kGroupInPort && isInstrumentGroup(p, id)) return true;
    for (const Wire& x : wiresOf(p)) {
      if (x.toMixer() || x.toRecordInput() || x.to != id || x.fromMixerOut()) continue;
      // (a group's In: what reaches its main input; its output: what reaches its Out terminal)
      if (group && x.param != (port == kGroupInPort ? kMainPort : kGroupOutPort)) continue;
      if (x.fromNoteSource() ? carriesNoteHz(p, x) : self(self, x.from, x.port)) return true;
    }
    return false;
  };
  return hz(hz, w.from, w.port);
}

template <class Each>
void WiresByEnd::make(size_t n, DeviceId Wire::*end, Each&& each) {
  at_.reserve(n / 2 + 1);
  each([&](const Wire& w) { ++at_[(w.*end).value].count; });
  uint32_t first = 0;
  for (auto& [id, r] : at_) {
    r.first = first;
    first += std::exchange(r.count, 0u);
  }
  wires_.resize(n);
  each([&](const Wire& w) {
    Range& r = at_.at((w.*end).value);
    wires_[r.first + r.count++] = &w;
  });
}
WiresByEnd::WiresByEnd(std::span<const Wire* const> wires, DeviceId Wire::*end) {
  make(wires.size(), end, [&](auto&& f) {
    for (const Wire* w : wires) f(*w);
  });
}
WiresByEnd::WiresByEnd(const WireList& wires, DeviceId Wire::*end) {
  make(wires.size(), end, [&](auto&& f) {
    for (const Wire& w : wires) f(w);
  });
}

bool carriesControl(const Project& p, const Wire& w, const WiresByTarget* into) {
  static constexpr std::string_view kAtoms[] = {
      "add",       "sub",    "mul",     "neg",   "min",     "max",        "clip",       "abs",
      "muladd",    "lerp",   "select",  "gain",  "gain_add", "curve",     "sign",       "floor",
      "gate_to_real", "db_to_gain", "gain_to_db", "cents_to_hz", "hz_to_cents", "z1", "latency", "lead", "svf",
      "channel",   "pack",   "voice_sum", "voice_last", "voice_highest", "voice_lowest", "voice_loudest",
      "voice.hz",  "voice.cents", "voice.gate", "voice.velocity", "voice.key", "voice.pressure", "voice.timbre"};
  constexpr size_t kMostBlocks = 64;
  std::vector<uint64_t> seen;
  auto control = [&](auto&& self, const Wire& x) -> bool {
    if (x.fromNoteSource()) {  // a note output, a MIDI track's notes; any other track's own signal is audio
      const Track* src = findTrackPtr(p, x.noteSource);
      return !x.port.empty() || (src != nullptr && src->kind == TrackKind::Midi);
    }
    if (x.fromMixerOut()) return false;
    const bool in = x.port == kGroupInPort;
    const uint64_t key = (uint64_t{x.from.value} << 1) | (in ? 1u : 0u);
    if (std::find(seen.begin(), seen.end(), key) != seen.end()) return true;  // (what reaches it is being asked)
    if (seen.size() >= kMostBlocks) return false;
    seen.push_back(key);
    const Device* d = findDevice(p, x.from).device;
    if (d == nullptr) return false;
    if (isNoteDevice(*d)) return true;
    if (!d->active) return isValueDevice(*d);  // a knob switched off gives nothing; any other block passes its input on
    const bool group = isGroupDevice(*d);
    if (isMetaDevice(*d)) {
      const meta::Type* t = meta::findType(metaDeviceType(*d));
      if (t == nullptr || t->outputs.empty()) return false;
      const meta::OutputSpec* o = &t->outputs.front();
      for (const meta::OutputSpec& s : t->outputs)
        if (s.name == x.port) o = &s;
      if (!o->control) return false;
    } else if (isAtomDevice(*d)) {
      if (std::find(std::begin(kAtoms), std::end(kAtoms), atomDeviceName(*d)) == std::end(kAtoms)) return false;
    } else if (!group && !isValueDevice(*d)) {
      return false;
    }
    auto reaches = [&](const Wire& y) {
      if (y.toMixer() || y.toRecordInput() || y.to != d->id) return false;
      if (!group) return true;
      return in ? y.param == kMainPort || y.param == "x" : y.param == kGroupOutPort;
    };
    if (into != nullptr) {
      const std::span<const Wire* const> leads = into->of(d->id);
      return std::all_of(leads.begin(), leads.end(), [&](const Wire* y) { return !reaches(*y) || self(self, *y); });
    }
    const WireList& all = wiresOf(p);
    return std::all_of(all.begin(), all.end(), [&](const Wire& y) { return !reaches(y) || self(self, y); });
  };
  return control(control, w);
}

void defaultLaw(const Project& p, Wire& w) {
  w.law = WireLaw::Raw;
  w.amount = 1.0;
  w.bipolar = false;
  if (!knobTarget(p, w)) return;
  const SourceRange r = declaredRange(p, w);
  w.law = WireLaw::Depth;
  w.amount = kDefaultWireAmount;
  w.bipolar = r.bipolar();
  // BR20.B: the note's Hz passed on by blocks whose range is not declared a pitch (a Matrix, Lanes, a Math module) would
  // be normalised as ±1 — 261 Hz is far outside it, so any depth throws the knob to its end. Such a cable starts at
  // depth 0 (the knob stays where it is) until the user sets it (QUESTIONS Q?-BR20.B-a).
  if (!r.pitch && carriesNoteHz(p, w)) {
    w.amount = 0.0;
    w.bipolar = true;
  }
}

}  // namespace pq::doc
