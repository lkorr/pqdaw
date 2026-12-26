// VS.4 / VS.4b / VS.5: painting on an EQ (pq/document/paint_eq.h).
#include "pq/document/paint_eq.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <memory>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/edit_automation.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/modules.h"
#include "pq/document/note_devices.h"
#include "pq/document/wire_depth.h"
#include "pq/graph/linear_rule.h"
#include "pq/meta/registry.h"

namespace pq::doc {

namespace {

const Device* memberOf(const std::vector<DevicePtr>& list, DeviceId id) noexcept {
  for (const DevicePtr& d : list)
    if (d->id == id) return d.get();
  return nullptr;
}

// How many blocks and cables an EQ as it is made has inside, without Mix blocks: more or fewer, and it was rebuilt or is modulated.
struct Shape {
  size_t blocks = 0, wires = 0;          // without its bands (chain A: In → Out)
  size_t bandBlocks = 0, bandWires = 0;  // in a band
  size_t partBlocks = 0, partWires = 0;  // … and more in one that is or was dynamic (VS.11)
  std::string name;                      // what it is called before the user calls it something
};
BlockSet emptyEq(IdSource& ids);
const Shape& shape() {
  static const Shape s = [] {  // lint-static-ok: immutable, UI thread and workers, never on the audio thread
    IdSource ids;
    const BlockSet eq = emptyEq(ids), band = eqBandBlocks(ids);
    const auto blocks = [](const BlockSet& set) {
      return static_cast<size_t>(std::count_if(set.devices.begin() + 1, set.devices.end(), [](const DevicePtr& d) { return !isGroupMixBlock(*d); }));
    };
    BandInfo info;
    info.group = band.devices.front()->id;
    const BlockSet part = bandDynamicsBlocks(ids, info, info.group, kGroupInPort);
    const auto own = static_cast<size_t>(std::count_if(part.devices.begin(), part.devices.end(), [&](const DevicePtr& d) { return d->group == info.group; }));
    return Shape{blocks(eq), eq.wires.size(), blocks(band), band.wires.size(), own, part.wires.size() - 1, eq.devices.front()->name};  // (its cable into Out is not one more)
  }();
  return s;
}

// A new EQ without bands: the default one's four and their wires left out, chain A's In → Out, the strip empty.
BlockSet emptyEq(IdSource& ids) {
  BlockSet set = eqBlocks(ids);
  const DeviceId eq = set.devices.front()->id;
  DeviceId chain;
  for (const DevicePtr& d : set.devices)
    if (d->group == eq && bandChainOf(*d) == 1) chain = d->id;
  std::vector<DeviceId> gone;
  for (const DevicePtr& d : set.devices)
    if (d->group == chain) gone.push_back(d->id);
  const size_t bands = gone.size();
  for (const DevicePtr& d : set.devices)
    if (std::find(gone.begin(), gone.begin() + static_cast<std::ptrdiff_t>(bands), d->group) != gone.begin() + static_cast<std::ptrdiff_t>(bands))
      gone.push_back(d->id);
  std::sort(gone.begin(), gone.end());
  const auto isGone = [&](DeviceId d) { return std::binary_search(gone.begin(), gone.end(), d); };
  std::erase_if(set.devices, [&](const DevicePtr& d) { return isGone(d->id); });
  std::erase_if(set.wires, [&](const Wire& w) { return isGone(w.from) || isGone(w.to); });
  Wire through;
  through.id = ids.wire();
  through.from = through.to = chain;
  through.port = std::string(kGroupInPort);
  through.param = std::string(kGroupOutPort);
  through.law = WireLaw::Raw;
  set.wires.push_back(std::move(through));
  auto group = std::make_shared<Device>(*set.devices.front());
  const std::vector<BandInfo> none[2];
  if (group->panel) group->panel = std::make_shared<const Panel>(layEqStrip(*group->panel, none));
  set.devices.front() = std::move(group);
  return set;
}

// ---- a band's curves --------------------------------------------------------------------------------------------------

struct BandCurves {
  dsp::Curve frequency, q, gain, threshold;
};
const BandCurves& bandCurves() {
  static const BandCurves c = [] {  // lint-static-ok: immutable, never on the audio thread
    IdSource ids;
    BandCurves out;
    for (const DevicePtr& d : eqBandBlocks(ids).devices) {
      const dsp::Curve* v = d->curve(kValueParam);
      if (v == nullptr) continue;
      switch (bandRole(*d)) {
        case BandRole::Frequency: out.frequency = *v; break;
        case BandRole::Q: out.q = *v; break;
        case BandRole::Gain: out.gain = *v; break;
        default: break;
      }
    }
    out.threshold = bandThresholdCurve();
    return out;
  }();
  return c;
}
const dsp::Curve* curveOf(BandRole role) {
  const BandCurves& c = bandCurves();
  return role == BandRole::Frequency ? &c.frequency : role == BandRole::Q ? &c.q : role == BandRole::Gain ? &c.gain : role == BandRole::Threshold ? &c.threshold : nullptr;
}

// ---- reading ------------------------------------------------------------------------------------------------------------

PaintParam paintParam(const Device& block) {
  PaintParam out;
  out.block = block.id;
  if (const dsp::Curve* c = block.curve(kValueParam)) out.curve = *c;
  if (const DeviceValue* v = block.param(kValueParam)) out.position = v->value;
  return out;
}

bool sameLane(const LanePtr& a, const LanePtr& b) noexcept {
  if (a == b) return true;
  if (!a || !b || a->points.size() != b->points.size()) return false;
  return std::equal(a->points.begin(), a->points.end(), b->points.begin(),
                    [](const Breakpoint& x, const Breakpoint& y) { return x.tick == y.tick && x.value == y.value && x.curve == y.curve; });
}

bool sameParam(const PaintParam& a, const PaintParam& b) noexcept {
  return a.curve == b.curve && sameLane(a.lane, b.lane) && (a.lane || a.position == b.position);
}

// ---- the way to the mixer -----------------------------------------------------------------------------------------------

// The cables of one track: those that start at a block of it, those that end at one or in its mixer. In id order each.
struct Cables {
  const Project& project;
  const Track& track;
  DeviceIndex blocks;
  std::vector<const Wire*> from, to, mixer;
  Cables(const Project& p, const Track& t) : project(p), track(t), blocks(t.devices) {
    for (const Wire& w : wiresOf(p)) {
      if (w.from.valid() && blocks.has(w.from)) from.push_back(&w);
      if (w.toMixer()) {
        if (w.mixer == t.id && w.param.empty()) mixer.push_back(&w);
      } else if (!w.toRecordInput() && blocks.has(w.to)) {
        to.push_back(&w);
      }
    }
    std::stable_sort(from.begin(), from.end(), [](const Wire* a, const Wire* b) { return a->from < b->from; });
    std::stable_sort(to.begin(), to.end(), [](const Wire* a, const Wire* b) { return a->to < b->to; });
  }
  std::span<const Wire* const> out(DeviceId d) const noexcept {
    const auto r = std::equal_range(from.begin(), from.end(), d, Less{true});
    return {r.first, r.second};
  }
  std::span<const Wire* const> into(DeviceId d) const noexcept {
    const auto r = std::equal_range(to.begin(), to.end(), d, Less{false});
    return {r.first, r.second};
  }
  // Whether cable `w` moves by steps and ramps, never as fast as a sound: a knob, automated or not, and what is worked out from such, by
  // whatever function; for the rest (notes, envelopes) as the document tells (wire_depth.h).
  bool control(const Wire& w) const {
    if (const Device* d = w.from.valid() ? blocks.find(w.from) : nullptr; d != nullptr && d->active && (isValueDevice(*d) || computes(*d))) {
      const auto [at, first] = moves.try_emplace(d->id.value, true);  // (asked for already on the way here: yes, as far as that goes)
      if (!first) return at->second;
      const std::span<const Wire* const> in = into(d->id);
      const bool yes = std::all_of(in.begin(), in.end(), [&](const Wire* x) { return control(*x); });
      return moves[d->id.value] = yes;
    }
    if (!every) {
      // (What leads to a cable of this track lies in it, unless one comes in from another one: then all of the song's may.)
      if (std::all_of(to.begin(), to.end(), [&](const Wire* x) { return !x->from.valid() || blocks.has(x->from); })) {
        every.emplace(to, &Wire::to);
      } else {
        beyond = true;
        std::vector<const Wire*> all;
        for (const Wire& x : wiresOf(project))
          if (!x.toMixer() && !x.toRecordInput()) all.push_back(&x);
        every.emplace(all, &Wire::to);
      }
    }
    return carriesControl(project, w, &*every);
  }
  mutable std::vector<std::pair<DeviceId, bool>> passed;  // letsPass()'s answers
  mutable bool beyond = false;                            // VS.27: control() had to look at cables that lead to other tracks' blocks

private:
  mutable std::unordered_map<uint32_t, bool> moves;  // control()'s answers, by block
  mutable std::optional<WiresByTarget> every;        // the cables that lead to those of this track, by where they end: made when asked for
  // An atom that gives something of what comes in now and of nothing else.
  static bool computes(const Device& d) {
    const std::optional<graph::AtomId> id = graph::AtomRegistry::builtin().find(atomDeviceName(d));  // ("": none)
    if (!id) return false;
    using namespace graph::atom_flags;
    const graph::AtomSignature& s = graph::atomSignature(*id);
    return !s.has(kStateful | kVariableState | kNeedsVoice | kNeedsTransport | kSideEffect) && s.category != graph::AtomCategory::Sample && s.category != graph::AtomCategory::Io;
  }
  struct Less {
    bool source;
    DeviceId of(const Wire* w) const noexcept { return source ? w->from : w->to; }
    bool operator()(const Wire* w, DeviceId d) const noexcept { return of(w) < d; }
    bool operator()(DeviceId d, const Wire* w) const noexcept { return d < of(w); }
  };
};

std::optional<double> fixedValue(const Cables& c, const Device& d, uint32_t depth = 0);

// How late a sound comes out of atom block `d`, as it reports (graph::lateFrames).
double atomLate(const Cables& c, const Device& d, const graph::AtomSignature& s) {
  if (s.latency == nullptr) return 0.0;
  std::vector<double> at;
  for (const graph::PortSpec& x : s.inputs) {
    const DeviceValue* v = d.setting(x.name) != nullptr ? d.setting(x.name) : d.param(x.name);
    at.push_back(v != nullptr ? v->value : static_cast<double>(x.defaultValue));
    for (const Wire* w : c.into(d.id))
      if (w->param == x.name) {
        const Device* from = w->amount == 1.0 ? c.blocks.find(w->from) : nullptr;
        at.back() = from != nullptr ? fixedValue(c, *from).value_or(std::numeric_limits<double>::quiet_NaN()) : std::numeric_limits<double>::quiet_NaN();
      }
  }
  return graph::lateFrames(s, at);
}

// What an atom block or an engine does with a sound at its input `port`: as a gain or a filter does (graph/linear_rule.h), what else
// comes in being controls; … and that is a product of it with another input.
struct Takes {
  bool sound = false, factor = false;
  double late = 0.0;  // how late it comes out, as reported (graph::lateFrames); NaN: not known
};
// An engine is asked by what it is made of: the circuit it is expanded into, with all in it driven that can be.
Takes engineTakes(const Device& d, std::string_view port) {
  const meta::Type* t = meta::findType(metaDeviceType(d));
  if (t == nullptr || t->chainInput < 0 || !(port.empty() || port == t->inputs[static_cast<size_t>(t->chainInput)].name)) return {};
  if (t->analyser) return {true};
  const std::vector<double> settings = metaSettings(d, "", *t);
  const std::vector<uint8_t> driven(t->params.size(), meta::kParamDriven), wired(t->inputs.size(), 1);
  meta::ExpandContext x;
  x.form = meta::Form::ChainAudio;
  x.voice = false;
  x.settings = settings, x.modulated = driven, x.wired = wired;
  const Result<meta::Expansion> e = meta::expand(*t, x, "engine");
  if (!e) return {};
  const std::optional<graph::NodeIndex> in = e->patch.indexOf(graph::NodeId{meta::kInputIdBase + static_cast<uint32_t>(t->chainInput)}),
                                        out = e->patch.indexOf(graph::NodeId{meta::kOutputIdBase});
  if (!in || !out) return {};
  const graph::SoundPath way = graph::soundPath(e->patch, *in, *out);
  // (A Stereo Imager's response lies close around the delay it reports, a room's does not.)
  const bool close = !way.response || std::all_of(e->resources.begin(), e->resources.end(), [](const meta::ResourceRequest& r) { return !r.convolve || r.imager != 0; });
  return {way.linear && close, false, way.late};
}
Takes takes(const Cables& c, const Device& d, std::string_view port) {
  if (isMetaDevice(d)) return engineTakes(d, port);
  const std::optional<graph::AtomId> id = graph::AtomRegistry::builtin().find(atomDeviceName(d));  // ("": none)
  const graph::LinearRule* r = id ? graph::linearRule(*id) : nullptr;
  if (r == nullptr) return {};
  const graph::AtomSignature& s = graph::atomSignature(*id);
  // (A lookahead's `lead`: it reports a latency and holds nothing back, so what comes out of it is printed too early.)
  if (s.latency != nullptr && !s.has(graph::atom_flags::kStateful)) return {};
  uint32_t at = 0;
  if (!port.empty()) {
    const auto named = [&](const graph::PortSpec& x) { return port == x.name; };
    const auto i = std::find_if(s.inputs.begin(), s.inputs.end(), named);
    if (i != s.inputs.end()) at = static_cast<uint32_t>(i - s.inputs.begin());
    else if (s.has(graph::atom_flags::kVariadicInputs) && port.starts_with(s.inputs.back().name)) at = static_cast<uint32_t>(s.inputs.size()) - 1;  // ("in3")
    else return {};
  }
  return {r->takes(s, at), at < 32 && (r->product >> at & 1u) != 0, atomLate(c, d, s)};
}

// What block `d` gives when nothing can move it: a stepped or constant value without a cable and a lane, a difference or a choice
// of such. The lowering folds these (lower.h "Structural value blocks").
std::optional<double> fixedValue(const Cables& c, const Device& d, uint32_t depth) {
  const std::span<const Wire* const> in = c.into(d.id);
  if (isValueDevice(d)) {
    const dsp::Curve* v = d.curve(kValueParam);
    const bool stands = v != nullptr && (v->step > 0.0 || v->min == v->max);
    const auto moves = [&](const LanePtr& l) { return l->param == ParamRef::device(d.id, kValueParam) && !l->points.empty(); };
    if (!stands || !in.empty() || std::any_of(c.track.lanes.begin(), c.track.lanes.end(), moves)) return std::nullopt;
    return valueBlockUnits(d);
  }
  const auto of = [&](std::string_view port) -> std::optional<double> {
    const auto w = std::find_if(in.begin(), in.end(), [&](const Wire* x) { return x->param == port; });
    const Device* from = w != in.end() && (*w)->amount == 1.0 ? c.blocks.find((*w)->from) : nullptr;
    return from != nullptr && depth < 8 ? fixedValue(c, *from, depth + 1) : std::nullopt;
  };
  if (atomDeviceName(d) == "sub") {
    const std::optional<double> a = of("a"), b = of("b");
    return a && b ? std::optional<double>(*a - *b) : std::nullopt;
  }
  if (atomDeviceName(d) != "mux") return std::nullopt;
  const std::optional<double> at = of("index");
  return at ? of(*at >= 1.0 ? "in1" : "in0") : std::nullopt;  // (two inputs: a larger one is not looked through)
}

// The input a choice (a mux of two) that stands is at: "in0", "in1"; "": it can move, or `d` is none.
std::string_view standsAt(const Cables& c, const Device& d) {
  if (atomDeviceName(d) != "mux") return {};
  const std::span<const Wire* const> in = c.into(d.id);
  if (std::any_of(in.begin(), in.end(), [](const Wire* w) { return w->param == "in2"; })) return {};
  for (const Wire* w : in)
    if (const Device* i = w->param == "index" && w->amount == 1.0 ? c.blocks.find(w->from) : nullptr; i != nullptr)
      if (const std::optional<double> at = fixedValue(c, *i)) return *at >= 1.0 ? "in1" : "in0";
  return {};
}

// What the Out of group `block` hears of what is in it, after the group itself: a meter beside the signal is not in it, nor what a
// choice that stands leaves out (the part of a band that is not dynamic).
std::vector<const Device*> heardOf(const Cables& c, const Device& block) {
  std::vector<const Device*> heard{&block};
  std::unordered_set<const Device*> seen{&block};
  for (size_t i = 0; i < heard.size(); ++i) {
    const std::string_view only = standsAt(c, *heard[i]);
    for (const Wire* w : c.into(heard[i]->id)) {
      if (i == 0 && w->param != kGroupOutPort) continue;
      if (!only.empty() && w->param != only) continue;
      const Device* d = w->from.valid() ? c.blocks.find(w->from) : nullptr;
      if (d != nullptr && seen.insert(d).second) heard.push_back(d);
    }
  }
  return heard;
}

// Whether a sound comes out of `block` as it went in: a meter, or it is switched off.
bool onlyShows(const Cables& c, const Device& block) {
  if (!block.active || isBusSendDevice(block)) return true;
  const auto shows = [](const Device& d) {
    const meta::Type* t = isMetaDevice(d) ? meta::findType(metaDeviceType(d)) : nullptr;
    return t != nullptr && t->analyser;
  };
  if (!isGroupDevice(block)) return shows(block);
  const std::vector<const Device*> heard = heardOf(c, block);
  return std::all_of(heard.begin() + 1, heard.end(), [&](const Device* d) { return shows(*d); });
}

// The sound's ways through block `block` of the chain, from where it comes in to where it goes out: whether there is nothing on them
// but what takes() a sound, no loop, and whether nothing else gets in there but controls. And whether it is as late on all of them: only at the
// track's top level are the others held back for the latest (lower.h "Aligned cables"); in a group they make an echo, which plays strokes twice.
class Ways {
public:
  Ways(const Cables& cables, const Device& block) : c(cables), top(block) {}
  bool pass() {
    if (!isGroupDevice(top)) return (!top.active || takes(c, top, kMainPort).sound) && controlled(top);
    for (const Device* d : heardOf(c, top)) heard.insert(d);
    if (!follow(top, kGroupInPort, 0.0)) return false;
    for (const auto& [d, m] : marks)
      if (!controlled(*d)) return false;
    // (What of a group goes by it: a knob's part, not an LFO's. It is held back as long as the rest: lower.cpp mixDevice.)
    return std::all_of(c.track.devices.begin(), c.track.devices.end(), [&](const DevicePtr& d) {
      if (!d->group.valid() || !isGroupMixBlock(*d)) return true;
      const Device* of = c.blocks.find(d->group);
      return (of != &top && marks.find(of) == marks.end()) || controlled(*d);
    });
  }

private:
  enum : uint8_t { kIn = 1, kInDone = 2, kOut = 4, kOutDone = 8, kFactor = 16 };  // a group's In and what comes out of it; an atom's: Out alone
  const Cables& c;
  const Device& top;
  std::unordered_set<const Device*> heard;               // by its Out
  struct Mark {
    uint8_t been = 0;
    double in = 0.0, out = 0.0;  // how late it came there, in frames at 48 kHz: to a group's In, and to its Out or the block
  };
  std::unordered_map<const Device*, Mark> marks;         // where the sound has been
  std::optional<double> cameOut;                         // how late, at the Out of `top`

  static bool sameTime(double a, double b) noexcept { return std::fabs(a - b) < 0.5; }
  bool sound(const Wire& w) const {
    const Device* d = w.from.valid() ? c.blocks.find(w.from) : nullptr;
    const auto m = d != nullptr ? marks.find(d) : marks.end();
    return m != marks.end() && (m->second.been & (w.port == kGroupInPort ? kIn : kOut)) != 0;
  }
  // Everything into `d` but the sound (at the block itself: what comes in at the front is it) is a control.
  bool controlled(const Device& d) const {
    const std::span<const Wire* const> in = c.into(d.id);
    const std::string_view only = standsAt(c, d);
    return std::all_of(in.begin(), in.end(), [&](const Wire* w) {
      return (&d == &top && w->param == kMainPort) || (!only.empty() && w->param != only) || sound(*w) || c.control(*w);
    });
  }
  // From output `port` of `at` on, where it is `late`.
  bool follow(const Device& at, std::string_view port, double late) {
    const uint8_t open = port == kGroupInPort ? kIn : kOut, done = port == kGroupInPort ? kInDone : kOutDone;
    marks[&at].been |= open;
    for (const Wire* w : c.out(at.id)) {
      if (isGroupDevice(at) && w->port != port) continue;
      const Device* d = w->toMixer() || w->toRecordInput() ? nullptr : c.blocks.find(w->to);
      if (d == nullptr || (d != &top && !c.blocks.contains(top.id, *d))) return false;  // (by a side door)
      if (heard.find(d) == heard.end()) continue;
      if (d == &top) {
        if (w->param != kGroupOutPort || (cameOut && !sameTime(*cameOut, late))) return false;
        cameOut = late;
        continue;
      }
      if (const std::string_view only = standsAt(c, *d); !only.empty() && w->param != only) continue;  // (not listened to)
      Mark& m = marks[d];
      std::string_view on = kMainPort;
      double own = 0.0;
      if (isGroupDevice(*d)) {
        if (w->param == kMainPort) on = d->active ? kGroupInPort : kMainPort;
        else if (w->param != kGroupOutPort) return false;
      } else if (d->active) {
        const Takes t = takes(c, *d, w->param);
        if (!t.sound || !mainOutput(at, *w)) return false;
        if (t.factor && (m.been & kFactor) != 0) return false;  // (the sound times itself)
        if (t.factor) m.been |= kFactor;
        own = std::isnan(t.late) ? 1e9 * d->id.value : t.late;  // (not known: as late as no other)
      }
      const uint8_t in = on == kGroupInPort ? kIn : kOut, out = on == kGroupInPort ? kInDone : kOutDone;
      double& came = on == kGroupInPort ? m.in : m.out;
      if ((m.been & in) == 0) {
        came = late;
        if (!follow(*d, on, late + own)) return false;
      } else if ((m.been & out) == 0 || !sameTime(came, late)) {  // (round and round: that keeps a sound; an echo)
        return false;
      }
    }
    marks[&at].been |= done;
    return true;
  }
  // (Of an engine only its first output is the sound.)
  static bool mainOutput(const Device& at, const Wire& w) {
    const meta::Type* t = isMetaDevice(at) ? meta::findType(metaDeviceType(at)) : nullptr;
    return t == nullptr || w.port.empty() || t->outputs.empty() || w.port == t->outputs.front().name;
  }
};

// Whether an EQ before `block`, a block of the chain, does what it would do behind it (EqPlace::Clear). By what the block is made of.
bool letsPass(const Cables& c, const Device& block) {
  if (!block.active || isBusSendDevice(block)) return true;  // (switched off: left out)
  for (const auto& [d, answer] : c.passed)
    if (d == block.id) return answer;
  const bool pass = Ways(c, block).pass();
  c.passed.emplace_back(block.id, pass);
  return pass;
}

// The one cable that takes the sound of block `at` on to the next block, out of the group it is in, or into the mixer (toMixer).
// Null: there is none, it parts, or it meets another one there.
const Wire* onward(const Cables& c, const Device& at) {
  const Wire* on = nullptr;
  for (const Wire* w : c.out(at.id)) {
    if (w->port != kMainPort) continue;
    const bool goes = w->toMixer() ? std::find(c.mixer.begin(), c.mixer.end(), w) != c.mixer.end()
                      : !w->toRecordInput() && ((w->param == kMainPort && c.blocks.has(w->to)) || (at.group.valid() && w->to == at.group && w->param == kGroupOutPort));
    if (!goes) continue;
    if (on != nullptr) return nullptr;
    on = w;
  }
  if (on == nullptr) return nullptr;
  if (on->toMixer()) return c.mixer.size() == 1 ? on : nullptr;
  for (const Wire* w : c.into(on->to))
    if (w->param == on->param && w != on) return nullptr;
  return on;
}

// Follows the sound out of the EQ to the track's mixer: PaintEq::place, next, and the oversampling of the groups around it.
void follow(const Cables& c, const Device& eq, PaintEq& out) {
  const Device* at = &eq;
  out.place = EqPlace::Beside;
  bool clear = true;
  for (size_t hops = 0; hops <= c.blocks.size(); ++hops) {
    const Wire* on = onward(c, *at);
    if (on == nullptr) return;
    if (on->toMixer()) {
      out.place = clear ? EqPlace::Clear : EqPlace::Under;
      return;
    }
    const Device* d = c.blocks.find(on->to);
    if (on->param == kGroupOutPort) {  // out of the group it is in
      if (!d->active) return;
      for (const DevicePtr& m : c.track.devices)  // (some of what goes in may go by it)
        if (m->group == d->id && isGroupMixBlock(*m) && (!groupMixFull(*m) || !c.into(m->id).empty())) return;
      out.oversample = std::max(out.oversample, groupOversampleFactor(*d));
    } else {
      if (!out.next.valid()) out.next = d->id;
      clear = clear && letsPass(c, *d);
    }
    at = d;
  }
}

}  // namespace

double PaintParam::positionAt(double tick) const noexcept {
  return lane ? evalAutomation(std::span<const Breakpoint>(lane->points), tick, position) : position;
}
double PaintParam::at(double tick) const noexcept { return dsp::evalCurveUnits(curve, positionAt(tick)); }

bool operator==(const PaintParam& a, const PaintParam& b) noexcept { return a.block == b.block && sameParam(a, b); }

bool PaintEq::told() const noexcept {
  return known && outputKnown && mixKnown && std::all_of(bands.begin(), bands.end(), [](const PaintBand& b) { return b.known; });
}

bool sameHearing(std::span<const PaintHeard> a, std::span<const PaintHeard> b) noexcept {
  const auto among = [](const PaintHeard& x, std::span<const PaintHeard> all) {
    return std::any_of(all.begin(), all.end(), [&](const PaintHeard& y) { return x.sidechain == y.sidechain && x.cable.amount == y.cable.amount && ops::sameSourceEnd(x.cable, y.cable); });
  };
  return a.size() == b.size() && std::all_of(a.begin(), a.end(), [&](const PaintHeard& x) { return among(x, b); }) &&
         std::all_of(b.begin(), b.end(), [&](const PaintHeard& x) { return among(x, a); });
}

bool operator==(const PaintEq& a, const PaintEq& b) noexcept {
  if (a.active != b.active || a.known != b.known || a.form != b.form || a.place != b.place) return false;
  if (a.outputDb != b.outputDb || a.outputKnown != b.outputKnown || a.mix != b.mix || a.mixKnown != b.mixKnown) return false;
  if (a.oversample != b.oversample || a.bands.size() != b.bands.size()) return false;
  return std::equal(a.bands.begin(), a.bands.end(), b.bands.begin(), [](const PaintBand& x, const PaintBand& y) {
    return x.type == y.type && x.stages == y.stages && x.active == y.active && x.known == y.known && x.moved == y.moved && sameParam(x.frequency, y.frequency) &&
           sameParam(x.q, y.q) && sameParam(x.gain, y.gain) && x.dynamic == y.dynamic &&
           (!x.dynamic || (sameParam(x.threshold, y.threshold) && sameParam(x.ratio, y.ratio) && sameParam(x.attack, y.attack) && sameParam(x.release, y.release) &&
                           sameHearing(x.hears, y.hears)));
  });
}

double paintPosition(BandRole role, double units) noexcept {
  const dsp::Curve* c = curveOf(role);
  return c != nullptr ? dsp::curvePosition(*c, dsp::curveOutput(*c, units)) : 0.0;
}
double paintUnits(BandRole role, double position) noexcept {
  const dsp::Curve* c = curveOf(role);
  return c != nullptr ? dsp::evalCurveUnits(*c, position) : 0.0;
}
const dsp::Curve* paintCurve(BandRole role) noexcept { return curveOf(role); }

namespace {

std::array<PaintParam*, 7> paramsOf(PaintBand& b) noexcept { return {&b.frequency, &b.q, &b.gain, &b.threshold, &b.ratio, &b.attack, &b.release}; }

// What EQ group `eq` of the track is, its chain A being `chain`.
PaintEq readEq(const Cables& c, const Device& eq, DeviceId chain) {
  const Track& t = c.track;
  PaintEq out;
  out.id = eq.id;
  out.name = eq.name;
  out.nested = eq.group.valid();
  out.active = eq.active;
  out.oversample = groupOversampleFactor(eq);
  const DeviceValue* made = eq.setting(kEqPaintedSetting);

  // The frame, chain A, its bands, what is in them.
  struct Inside {
    PaintBand band;
    size_t blocks = 0, wires = 0;  // in it, without a Mix
    bool on = false;               // VS.11: its Dynamic
    bool extra() const noexcept { return band.threshold.block.valid(); }
  };
  std::vector<Inside> bands;
  std::vector<std::pair<DeviceId, DeviceId>> inside;  // everything in the EQ, and the band it is in or is (invalid: none)
  std::vector<DeviceId> output, mix;                  // (one each)
  size_t frame = 0;
  for (const DevicePtr& d : t.devices) {
    if (d->group == eq.id) {
      inside.emplace_back(d->id, DeviceId{});
      if (isGroupMixBlock(*d)) {
        mix.push_back(d->id);
        out.mixKnown = out.mixKnown && d->active;
        const dsp::Curve* law = d->curve(kValueParam);
        const DeviceValue* knob = d->param(kValueParam);
        if (law != nullptr && knob != nullptr) out.mix = std::clamp(static_cast<double>(dsp::evalCurve(*law, knob->value)), 0.0, 1.0);
        continue;
      }
      ++frame;
      out.known = out.known && d->active;
      if (eqRole(*d) == EqRole::Mode && valueBlockUnits(*d) != 0.0) out.form = EqForm::Split;
      else if (eqRole(*d) == EqRole::Output) out.outputDb = valueBlockUnits(*d), output.push_back(d->id);
    } else if (d->group == chain) {
      inside.emplace_back(d->id, d->id);
      if (!isGroupDevice(*d)) {  // (a chain holds bands, nothing else)
        out.form = EqForm::Rebuilt;
        continue;
      }
      Inside b;
      b.band.id = d->id;
      b.band.active = d->active;
      b.band.strokes = d->setting(kBandStrokesSetting) != nullptr;
      b.band.known = !d->active || groupOversampleFactor(*d) == 1;
      bands.push_back(std::move(b));
    }
  }
  for (const DevicePtr& d : t.devices) {
    if (!d->group.valid()) continue;
    const auto b = std::find_if(bands.begin(), bands.end(), [&](const Inside& x) { return x.band.id == d->group; });
    if (b == bands.end()) continue;
    inside.emplace_back(d->id, b->band.id);
    b->band.known = b->band.known && d->active && (!isGroupMixBlock(*d) || groupMixFull(*d));
    if (isGroupMixBlock(*d)) continue;
    ++b->blocks;
    if (atomDeviceName(*d) == "band_dynamics") b->band.share = d->id;
    if (bandRole(*d) == BandRole::Sidechain) b->band.sidechain = d->id;
    if (!isValueDevice(*d)) continue;
    switch (bandRole(*d)) {
      case BandRole::Frequency: b->band.frequency = paintParam(*d); break;
      case BandRole::Q: b->band.q = paintParam(*d); break;
      case BandRole::Gain: b->band.gain = paintParam(*d); break;
      case BandRole::Stages: b->band.stages = static_cast<uint32_t>(std::lround(std::clamp(valueBlockUnits(*d), 1.0, 64.0))); break;
      case BandRole::Type: b->band.type = static_cast<uint32_t>(std::lround(std::clamp(valueBlockUnits(*d), 0.0, 7.0))); break;
      case BandRole::Dynamic: b->on = valueBlockUnits(*d) >= 0.5; break;
      case BandRole::Threshold: b->band.threshold = paintParam(*d); break;
      case BandRole::Ratio: b->band.ratio = paintParam(*d); break;
      case BandRole::Attack: b->band.attack = paintParam(*d); break;
      case BandRole::Release: b->band.release = paintParam(*d); break;
      default: break;
    }
  }
  for (Inside& b : bands) b.band.dynamic = b.on && b.band.share.valid() && bandTypeHasGain(b.band.type);
  const Shape& s = shape();
  out.known = out.known && frame == s.blocks;
  for (Inside& b : bands) {
    b.band.known = b.band.known && b.blocks == s.bandBlocks + (b.extra() ? s.partBlocks : 0);
    if (!b.band.frequency.block.valid() || !b.band.q.block.valid() || !b.band.gain.block.valid()) out.form = EqForm::Rebuilt;
  }

  // The cables that end inside: how many, each where it belongs, and the series. (What drives the Output or the Mix is no part of
  // the frame; at a band all but the one that comes in, which is the chain's.)
  std::sort(inside.begin(), inside.end());
  const auto bandOf = [&](DeviceId d) { return std::find_if(bands.begin(), bands.end(), [&](const Inside& x) { return x.band.id == d; }); };
  size_t wires = 0;
  for (const auto& [d, in] : inside)
    for (const Wire* w : c.into(d)) {
      if (std::find(output.begin(), output.end(), d) != output.end()) out.outputKnown = false;
      else if (std::find(mix.begin(), mix.end(), d) != mix.end()) out.mixKnown = false;
      else if (const auto b = in.valid() ? bandOf(in) : bands.end(); b != bands.end() && !(d == in && w->param == kMainPort)) {
        // (what a band is to hear: the chain's In, another track. While it is not dynamic nothing hears it.)
        if (b->extra() && !w->normal && w->param == kMainPort && d != in && c.blocks.find(d) != nullptr && isGroupDevice(*c.blocks.find(d))) {
          if (b->band.dynamic && w->from != chain) b->band.hears.push_back({*w, d == b->band.sidechain});
          continue;
        }
        ++b->wires, b->band.known = b->band.known && w->amount == 1.0;
      }
      else ++wires, out.known = out.known && w->amount == 1.0;
    }
  for (const Wire* w : c.into(eq.id)) wires += w->param == kGroupOutPort ? 1u : 0u;
  out.known = out.known && wires == s.wires + bands.size();
  for (Inside& b : bands) b.band.known = b.band.known && b.wires == s.bandWires + (b.extra() ? s.partWires : 0);
  for (DeviceId at = chain; out.bands.size() < bands.size();) {
    const Inside* next = nullptr;
    for (const Wire* w : c.out(at))
      if (next == nullptr && w->to.valid() && w->param == kMainPort && w->port == (at == chain ? kGroupInPort : kMainPort))
        for (const Inside& b : bands)
          if (b.band.id == w->to && std::none_of(out.bands.begin(), out.bands.end(), [&](const PaintBand& x) { return x.id == w->to; })) next = &b;
    if (next == nullptr) break;
    out.bands.push_back(next->band);
    at = next->band.id;
  }
  if (out.bands.size() != bands.size()) out.form = EqForm::Rebuilt;
  out.known = out.known && out.form == EqForm::Plain;

  for (const LanePtr& l : t.lanes) {
    if (!isDeviceParamKind(l->param.kind) || l->param.kind == ParamKind::WireAmount || l->points.empty()) continue;  // (a cable: counted)
    const DeviceId of{l->param.owner};
    const auto in = std::lower_bound(inside.begin(), inside.end(), std::pair{of, DeviceId{}});
    if (of != eq.id && (in == inside.end() || in->first != of)) continue;
    const bool value = l->param == ParamRef::device(of, kValueParam);
    if (std::find(output.begin(), output.end(), of) != output.end()) {
      out.outputKnown = false;
    } else if (std::find(mix.begin(), mix.end(), of) != mix.end()) {
      out.mixKnown = false;
    } else if (of == eq.id || !in->second.valid()) {
      out.known = false;
    } else {
      for (PaintBand& b : out.bands) {
        if (b.id != in->second) continue;
        PaintParam* at = nullptr;
        for (PaintParam* q : paramsOf(b))
          if (value && q->block == of) at = q;
        if (at != nullptr) at->lane = l;
        else b.known = false;
      }
    }
  }
  for (PaintBand& b : out.bands) b.moved = !b.known, b.known = b.known && !b.dynamic;
  out.painted = (eq.name.empty() || eq.name == s.name) && (made != nullptr ? made->value != 0.0
                                                    : !out.bands.empty() && std::all_of(out.bands.begin(), out.bands.end(), [](const PaintBand& b) { return b.strokes; }));
  out.drawn = made != nullptr || std::any_of(out.bands.begin(), out.bands.end(), [](const PaintBand& b) { return b.strokes; });
  follow(c, eq, out);
  return out;
}

// The limiter that ends the chain of `t` (null: none): meters and what is switched off after it do not count. One that is switched
// off is one too: it may be on again when the song is exported.
const Device* endLimiter(const Cables& c, const MainPath& path) {
  if (!path.complete) return nullptr;
  const Device* off = nullptr;
  for (size_t i = path.blocks.size(); i-- > 0;) {
    const Device& d = *path.blocks[i];
    bool limits = d.module == "limiter";
    if (!limits && d.plugin != nullptr) {
      std::string name = d.plugin->name;
      for (char& ch : name) ch = ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
      limits = name.find("limit") != std::string::npos || name.find("maximi") != std::string::npos;
    }
    if (limits && !d.active) off = &d;
    if (onlyShows(c, d)) continue;
    return limits ? &d : off;
  }
  return off;
}

}  // namespace

const PaintEq* paintEqIn(const std::vector<PaintEq>& all, const PaintTarget& target) noexcept {
  const PaintEq *last = nullptr, *drawn = nullptr;
  for (const PaintEq& e : all) {
    if (target.eq.valid() && e.id == target.eq) return &e;
    if (e.nested || !e.active || !e.known) continue;
    if (e.place == EqPlace::Clear || e.limited) last = &e;
    if (e.drawn && e.place != EqPlace::Beside) drawn = &e;
  }
  return target.fresh ? nullptr : drawn != nullptr ? drawn : last;
}

namespace {
std::vector<PaintEq> eqsOf(const Cables& cables);
// Whether there is an EQ on the track: asked before all else, a track without one costs a look at its blocks.
bool anyEq(const Track* t) { return t != nullptr && std::any_of(t->devices.begin(), t->devices.end(), [](const DevicePtr& d) { return bandChainOf(*d) == 1; }); }

// ---- one EQ out of two ----------------------------------------------------------------------------------------------------

std::string calledOr(const Device& d, const char* none) { return d.name.empty() ? std::string(none) : d.name; }

// Why the bands of `from` cannot act in `into`, which has `bands` and turns by `db` then.
std::string mergeProblem(const Cables& c, const PaintEq& into, const PaintEq& from, size_t bands, double db) {
  if (into.form != EqForm::Plain || from.form != EqForm::Plain) return "One of the two works on left and right, or mid and side, apart, or was rebuilt inside.";
  if (!into.known || !from.known) return "One of the two was changed inside: it is more than its bands.";
  if (!into.active || !from.active) return "One of the two is switched off.";
  if (!into.mixKnown || !from.mixKnown || into.mix != 1.0 || from.mix != 1.0) return "The Mix of one of the two is not at 100 %.";
  if (into.oversample != from.oversample) return "They are not oversampled alike.";
  if (!from.outputKnown || (!into.outputKnown && from.outputDb != 0.0)) return "The Output of one of the two is automated.";
  if (std::fabs(db) > 24.0) return "Their Outputs add up to more than 24 dB.";
  if (bands > kMaxBandsPerChain) return "Together they have more than " + std::to_string(kMaxBandsPerChain) + " bands.";
  for (const PaintBand& b : from.bands)
    if (b.active && b.dynamic) return "A dynamic band of this one answers to what comes out of the other one.";
  // The way from the one to the other: only what lets an EQ pass, and nobody else who hears it there.
  std::vector<const Device*> way{c.blocks.find(into.id)};
  for (;;) {
    const Device& at = *way.back();
    const Wire* on = onward(c, at);
    if (on == nullptr || on->toMixer() || on->param == kGroupOutPort) return "The one does not lead into the other alone.";
    const auto aside = [&](const Wire* w) { return w != on && (!isGroupDevice(at) || w->port != kGroupInPort); };
    if (const auto out = c.out(at.id); std::any_of(out.begin(), out.end(), aside)) return calledOr(at, "What is between the two") + " is also heard elsewhere.";
    const Device& d = *c.blocks.find(on->to);
    way.push_back(&d);
    if (d.id == from.id) break;
    if (isBusSendDevice(d) && d.active) return calledOr(d, "A send") + " takes the sound between the two.";
    if (!letsPass(c, d)) return calledOr(d, "What is between the two") + " does not do the same to what an EQ changed.";
    if (way.size() > c.blocks.size()) return "The one does not lead into the other.";
  }
  if (way.size() > 2)
    for (const PaintBand& b : from.bands)
      if (b.active && b.moved) return "A cable or automation moves more of a band than its frequency, Q and gain.";
  for (const Wire* w : c.from)  // (from inside)
    for (size_t i = 1; i < way.size(); ++i) {
      const Device* of = c.blocks.find(w->from);
      if (of == way[i] ? w->port != kGroupInPort : !c.blocks.contains(way[i]->id, *of)) continue;
      const Device* to = w->toMixer() || w->toRecordInput() ? nullptr : c.blocks.find(w->to);
      if (to == nullptr || (to != way[i] && !c.blocks.contains(way[i]->id, *to))) return calledOr(*way[i], "One of them") + " is also heard elsewhere.";
    }
  return {};
}

// Of `all`, in the order of the signal, those that painting puts together when it touches `e`: the first is the one that is left.
std::vector<const PaintEq*> together(const Cables& c, const std::vector<PaintEq>& all, const PaintEq& e) {
  const auto may = [](const PaintEq& x) { return x.painted && !x.nested && std::none_of(x.bands.begin(), x.bands.end(), [](const PaintBand& b) { return b.active && b.moved; }); };
  std::vector<const PaintEq*> out{&e};
  if (!may(e)) return out;
  size_t bands = e.bands.size();
  double db = e.outputDb;
  const auto joins = [&](const PaintEq& more, const PaintEq& into, const PaintEq& from) {
    // (With a band left for what is painted.)
    if (!may(more) || !mergeProblem(c, into, from, bands + more.bands.size() + 1, db + more.outputDb).empty()) return false;
    bands += more.bands.size(), db += more.outputDb;
    return true;
  };
  const auto at = static_cast<size_t>(&e - all.data());
  for (size_t i = at; i-- > 0;)
    if (joins(all[i], all[i], *out.front())) out.insert(out.begin(), &all[i]);
  for (size_t i = at + 1; i < all.size(); ++i)
    if (joins(all[i], *out.back(), all[i])) out.push_back(&all[i]);
  return out;
}

}  // namespace

std::vector<PaintEq> paintEqs(const Project& p, TrackId track) {
  const Track* t = findTrackPtr(p, track);
  return anyEq(t) ? eqsOf(Cables(p, *t)) : std::vector<PaintEq>{};
}

TrackEqs trackEqs(const Project& p, TrackId track) {
  TrackEqs out;
  const Track* t = findTrackPtr(p, track);
  if (!anyEq(t)) return out;
  const Cables c(p, *t);
  out.eqs = eqsOf(c);
  out.beyond = c.beyond;
  out.homes.reserve(out.eqs.size());
  for (const PaintEq& e : out.eqs) {
    std::vector<uint32_t>& home = out.homes.emplace_back();
    for (const PaintEq* one : together(c, out.eqs, e)) home.push_back(static_cast<uint32_t>(one - out.eqs.data()));
  }
  return out;
}

std::optional<PaintHome> TrackEqs::home(const PaintTarget& target) const {
  const PaintEq* e = paintEqIn(eqs, target);
  if (e == nullptr) return std::nullopt;
  const std::vector<uint32_t>& one = homes[static_cast<size_t>(e - eqs.data())];
  PaintHome out{eqs[one.front()], {}};
  for (size_t i = 1; i < one.size(); ++i) out.joins.push_back(eqs[one[i]].id);
  return out;
}

namespace {
thread_local uint64_t reads = 0;  // paintEqReads()
}
uint64_t paintEqReads() noexcept { return reads; }

namespace {
std::vector<PaintEq> eqsOf(const Cables& cables) {
  ++reads;
  std::vector<PaintEq> out;
  const Track* t = &cables.track;
  const Project& p = cables.project;
  // An EQ: a group that holds chain A and chain B.
  std::vector<std::pair<const Device*, DeviceId>> eqs;  // with its chain A
  for (const DevicePtr& a : t->devices)
    if (a->group.valid() && bandChainOf(*a) == 1 &&
        std::any_of(t->devices.begin(), t->devices.end(), [&](const DevicePtr& b) { return b->group == a->group && bandChainOf(*b) == 2; }) &&
        std::none_of(eqs.begin(), eqs.end(), [&](const auto& e) { return e.first->id == a->group; }))
      if (const Device* eq = memberOf(t->devices, a->group); eq != nullptr && isGroupDevice(*eq)) eqs.emplace_back(eq, a->id);
  if (eqs.empty()) return out;
  const MainPath path = mainPath(p, *t);
  std::vector<std::pair<int32_t, PaintEq>> placed;
  for (const auto& [eq, chain] : eqs) {
    const DeviceId outer = outermostGroup(t->devices, eq->id);
    const int32_t at = path.indexOf(outer.valid() ? outer : eq->id);
    placed.emplace_back(at >= 0 ? at : INT32_MAX, readEq(cables, *eq, chain));
  }
  std::stable_sort(placed.begin(), placed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  // Before the limiter that ends the chain: what is between lets them pass.
  if (const Device* limiter = endLimiter(cables, path))
    for (int32_t i = path.indexOf(limiter->id) - 1; i >= 0; --i) {
      const Device& d = *path.blocks[static_cast<size_t>(i)];
      const auto e = std::find_if(placed.begin(), placed.end(), [&](const auto& x) { return x.second.id == d.id; });
      if (e != placed.end()) e->second.limited = e->second.place == EqPlace::Under;
      if (!letsPass(cables, d)) break;
    }
  for (auto& [at, e] : placed) out.push_back(std::move(e));
  return out;
}
}  // namespace

MovedCables::MovedCables(const Project& a, const Project& b) {
  if (a.wires == b.wires) return;
  const auto ends = [&](const Wire& w) {
    for (const DeviceId d : {w.from, w.to})
      if (d.valid()) blocks_.push_back(d.value);
    for (const TrackId t : {w.noteSource, w.mixer, w.recordInput})
      if (t.valid()) tracks_.push_back(t.value);
  };
  const WireList &x = wiresOf(a), &y = wiresOf(b);  // (by id; the versions of a document share the chunks that an edit left alone)
  auto i = x.begin(), j = y.begin();
  while (i != x.end() || j != y.end()) {
    if (j == y.end() || (i != x.end() && i->id < j->id)) {
      ends(*i), ++i;
    } else if (i == x.end() || j->id < i->id) {
      ends(*j), ++j;
    } else {
      if (&*i != &*j && !(*i == *j)) ends(*i), ends(*j);
      ++i, ++j;
    }
  }
  for (std::vector<uint32_t>* v : {&blocks_, &tracks_}) {
    std::sort(v->begin(), v->end());
    v->erase(std::unique(v->begin(), v->end()), v->end());
  }
}

bool MovedCables::at(const Track& t, bool beyond) const noexcept {
  if (beyond && !(blocks_.empty() && tracks_.empty())) return true;
  if (std::binary_search(tracks_.begin(), tracks_.end(), t.id.value)) return true;
  return !blocks_.empty() && std::any_of(t.devices.begin(), t.devices.end(), [&](const DevicePtr& d) { return std::binary_search(blocks_.begin(), blocks_.end(), d->id.value); });
}

void playKnobs(std::vector<PaintEq>& eqs, std::span<const ParamRef> overridden) {
  if (overridden.empty()) return;
  for (PaintEq& e : eqs)
    for (PaintBand& b : e.bands)
      for (PaintParam* q : paramsOf(b))
        if (q->lane && std::binary_search(overridden.begin(), overridden.end(), ParamRef::device(q->block, kValueParam))) q->lane = nullptr;
}

DeviceId paintEqOf(const Project& p, const PaintTarget& target) {
  const std::vector<PaintEq> all = paintEqs(p, target.track);
  const PaintEq* e = paintEqIn(all, target);
  return e != nullptr ? e->id : DeviceId{};
}

std::optional<PaintEq> paintEq(const Project& p, const PaintTarget& target) {
  const std::vector<PaintEq> all = paintEqs(p, target.track);
  const PaintEq* e = paintEqIn(all, target);
  return e != nullptr ? std::optional<PaintEq>(*e) : std::nullopt;
}

EqMerge eqMerge(const Project& p, DeviceId eq) {
  const Track* t = findDevice(p, eq).track;
  if (!anyEq(t)) return {};
  const Cables c(p, *t);
  const std::vector<PaintEq> all = eqsOf(c);
  const auto it = std::find_if(all.begin(), all.end(), [&](const PaintEq& e) { return e.id == eq; });
  if (it == all.end()) return {};
  const DeviceId in = c.blocks.find(eq)->group;
  for (auto before = it; before != all.begin();) {
    --before;
    if (c.blocks.find(before->id)->group != in) continue;
    if (t->frozen) return {before->id, "This track is frozen: unfreeze it first."};
    return {before->id, mergeProblem(c, *before, *it, before->bands.size() + it->bands.size(), before->outputDb + it->outputDb)};
  }
  return {};
}

std::optional<PaintEq> paintEqSide(const Project& p, DeviceId eq, uint32_t chain) {
  const std::optional<EqInfo> e = eqInfo(p, eq);
  if (!e || chain > 1) return std::nullopt;
  const DeviceLoc l = findDevice(p, eq);
  PaintEq out = readEq(Cables(p, *l.track), *l.device, e->chain[chain]);
  const auto inside = std::count_if(l.track->devices.begin(), l.track->devices.end(), [&](const DevicePtr& d) { return d->group == e->chain[chain]; });
  return static_cast<size_t>(inside) == out.bands.size() ? std::optional<PaintEq>(std::move(out)) : std::nullopt;
}

std::string paintRefusal(const Project& p, const PaintTarget& target) {
  const std::vector<PaintEq> all = paintEqs(p, target.track);
  return paintRefusal(p, target, paintEqIn(all, target));
}

std::string paintRefusal(const Project& p, const PaintTarget& target, const PaintEq* e) {
  const Track* t = findTrackPtr(p, target.track);
  if (t == nullptr) return "This track is gone.";
  if (t->frozen) return "This track is frozen: unfreeze it first.";
  if (e != nullptr) {
    if (e->form == EqForm::Split) return "This EQ works on left and right, or mid and side, apart. Set its Mode to Stereo to draw on it or to change what is drawn, or choose another one.";
    if (e->form == EqForm::Rebuilt) return "This EQ was rebuilt inside, so nothing can be drawn into it. Choose another one.";
    return {};
  }
  if (t->kind != TrackKind::Midi) return {};
  for (const Wire& w : wiresOf(p)) {
    if (!w.toMixer() || w.mixer != t->id || !w.param.empty() || w.fromNoteSource()) continue;
    const Device* d = memberOf(t->devices, w.from);
    if (d != nullptr && !isNoteDevice(*d)) return {};
  }
  return "This track has no instrument yet: there is nothing to draw on.";
}

Project withoutPaintEqs(Project p, TrackId track) {
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr) return p;
  // Whole EQs; of one that is not told, its bands that are (they are in series as the EQs are), its Mix, its Output.
  std::vector<DeviceId> eqs, gone, rest, neutral;
  const auto inEq = [&](DeviceId eq, auto&& is) {
    for (const DevicePtr& d : t->devices)
      if (d->group == eq && is(*d)) return d->id;
    return DeviceId{};
  };
  for (const PaintEq& e : paintEqs(p, track)) {
    if (!e.exact()) continue;
    if (e.told()) {
      eqs.push_back(e.id);
      continue;
    }
    rest.push_back(inEq(e.id, [](const Device& d) { return bandChainOf(d) == 1; }));
    neutral.push_back(e.id);
    for (const PaintBand& b : e.bands)
      if (b.known) eqs.push_back(b.id);
    if (e.outputKnown) neutral.push_back(inEq(e.id, [](const Device& d) { return eqRole(d) == EqRole::Output; }));
    if (const DeviceId m = e.mixKnown ? inEq(e.id, [](const Device& d) { return isGroupMixBlock(d); }) : DeviceId{}; m.valid()) gone.push_back(m);
  }
  // (Three levels: an EQ, its chains, their bands.)
  gone.insert(gone.end(), eqs.begin(), eqs.end());
  for (size_t before = 0; before != gone.size();) {
    before = gone.size();
    for (const DevicePtr& d : t->devices)
      if (d->group.valid() && std::find(gone.begin(), gone.end(), d->group) != gone.end() && std::find(gone.begin(), gone.end(), d->id) == gone.end())
        gone.push_back(d->id);
  }
  std::sort(gone.begin(), gone.end());
  const auto isGone = [&](DeviceId d) { return d.valid() && std::binary_search(gone.begin(), gone.end(), d); };
  // What goes into an EQ from outside, through the EQs before it.
  std::vector<std::pair<DeviceId, std::vector<Wire>>> feeds;
  const auto feedsOf = [&](auto&& self, DeviceId eq, size_t depth) -> std::vector<Wire> {
    for (const auto& [e, f] : feeds)
      if (e == eq) return f;
    std::vector<Wire> f;
    for (const Wire& w : wiresOf(p)) {
      if (w.toMixer() || w.toRecordInput() || w.to != eq || !w.param.empty()) continue;
      if (!isGone(w.from)) {
        f.push_back(w);
      } else if (w.port.empty() && depth < eqs.size()) {
        for (const Wire& x : self(self, w.from, depth + 1)) f.push_back(x);
      }
    }
    feeds.emplace_back(eq, f);
    return f;
  };
  WireVec wires;
  std::vector<Wire> mixer;
  const auto numbered = [&](const Wire& w) {
    if (w.toMixer()) return w.mixer == track && w.param.empty();
    if (rest.empty() || w.toRecordInput() || !w.from.valid()) return false;
    const auto at = [&](DeviceId d) {  // a chain of such a rest, or a band in it
      const Device* x = memberOf(t->devices, d);
      return x != nullptr && (std::find(rest.begin(), rest.end(), d) != rest.end() || std::find(rest.begin(), rest.end(), x->group) != rest.end());
    };
    return at(w.from) && at(w.to);
  };
  const auto keep = [&](Wire w) {
    if (numbered(w)) mixer.push_back(std::move(w));
    else wires.push_back(std::move(w));
  };
  for (const Wire& w : wiresOf(p)) {
    if (!w.toMixer() && !w.toRecordInput() && isGone(w.to)) continue;
    if (!isGone(w.from)) {
      keep(w);
    } else if (w.port.empty() && std::find(eqs.begin(), eqs.end(), w.from) != eqs.end()) {
      for (const Wire& f : feedsOf(feedsOf, w.from, 0)) {
        Wire j = w;
        j.from = f.from;
        j.noteSource = f.noteSource;
        j.mixerOut = f.mixerOut;
        j.port = f.port;
        keep(std::move(j));
      }
    }
  }
  // Numbered by their ends: a new EQ's links have new ids, what they mean is the same.
  const auto key = [](const Wire& w) { return std::tie(w.mixer, w.to, w.param, w.noteSource, w.from, w.port); };
  std::sort(mixer.begin(), mixer.end(), [&](const Wire& a, const Wire& b) { return key(a) < key(b); });
  uint32_t n = UINT32_MAX - static_cast<uint32_t>(mixer.size());
  for (Wire& w : mixer) {
    w.id = WireId{n++};
    w.tap.reset();
    w.route.clear();
    wires.push_back(std::move(w));
  }
  p.wires = wires.empty() ? nullptr : std::make_shared<const WireList>(std::move(wires));
  if (gone.empty() && neutral.empty()) return p;
  auto next = std::make_shared<Track>(*t);
  for (DevicePtr& d : next->devices) {
    if (std::find(neutral.begin(), neutral.end(), d->id) == neutral.end()) continue;
    auto bare = std::make_shared<Device>(*d);
    bare->panel = nullptr;  // (its strip follows its bands)
    if (eqRole(*bare) == EqRole::Output) bare->params.clear();
    d = std::move(bare);
  }
  std::erase_if(next->devices, [&](const DevicePtr& d) { return isGone(d->id); });
  std::erase_if(next->lanes, [&](const LanePtr& l) {
    return isDeviceParamKind(l->param.kind) && l->param.kind != ParamKind::WireAmount && isGone(DeviceId{l->param.owner});
  });
  const auto put = [&](auto&& self, std::vector<TrackPtr>& list) -> bool {
    for (TrackPtr& x : list) {
      if (x->id == track) {
        x = next;
        return true;
      }
      if (x->children.empty()) continue;
      std::vector<TrackPtr> children = x->children;
      if (!self(self, children)) continue;
      auto g = std::make_shared<Track>(*x);
      g->children = std::move(children);
      x = std::move(g);
      return true;
    }
    return false;
  };
  if (!put(put, p.tracks) && !put(put, p.returns) && p.master && p.master->id == track) p.master = next;
  return p;
}

namespace ops {

using namespace detail;

namespace {

// The EQ into the track's chain, last, or before the limiter that ends the master's: every main link into the mixer (the
// limiter) goes into it, it goes there.
Status placeLast(Steps& k, IdSource& ids, TrackId track, DeviceId eq) {
  const Track* t = findTrackPtr(k.doc(), track);
  const Device* before = endLimiter(Cables(k.doc(), *t), mainPath(k.doc(), *t));
  const DeviceId limiter = before != nullptr ? before->id : DeviceId{};
  std::vector<Wire> into;
  for (const Wire& w : wiresOf(k.doc()))
    if (limiter.valid() ? !w.toMixer() && !w.toRecordInput() && w.to == limiter && w.param == kMainPort : w.toMixer() && w.mixer == track && w.param.empty()) into.push_back(w);
  if (into.empty()) return splice(k, ids, track, eq, kAppend);  // (nothing reaches the mixer yet)
  for (const Wire& w : into) PQ_DOC_TRY(k.add(RemoveWire{w.id}));
  for (const Wire& w : into) {
    Wire l = mainLink(ids, endFrom(w), End{eq, {}});
    l.port = w.port;
    PQ_DOC_TRY(k.add(AddWire{std::move(l)}));
  }
  return k.add(AddWire{mainLink(ids, End{eq, {}}, limiter.valid() ? End{limiter, {}} : End{{}, track})});
}

// The target's EQ in k.doc(), a new one at the end when it has none.
Result<DeviceId> ensure(Steps& k, IdSource& ids, const PaintTarget& target) {
  if (const DeviceId have = paintEqOf(k.doc(), target); have.valid()) return have;
  const BlockSet set = emptyEq(ids);
  const DeviceId eq = set.devices.front()->id;
  PQ_DOC_TRY(k.addBlocks(target.track, set));
  PQ_DOC_TRY(k.add(SetDeviceSetting{eq, std::string(kEqPaintedSetting), target.fresh ? 0.0 : 1.0}));
  PQ_DOC_TRY(placeLast(k, ids, target.track, eq));
  return eq;
}

// `stretch` into the lane of value block `block`, made when there is none (header: it holds the knob's value outside).
Status writeLane(Steps& k, IdSource& ids, TrackId track, DeviceId block, std::span<const Breakpoint> stretch) {
  if (stretch.empty()) return ok();
  const Track* t = findTrackPtr(k.doc(), track);
  const ParamRef param = ParamRef::device(block, kValueParam);
  std::vector<Breakpoint> points(stretch.begin(), stretch.end());
  for (Breakpoint& b : points) {
    if (!std::isfinite(b.value)) return invalid("values must be finite");
    b.value = std::clamp(b.value, 0.0f, 1.0f);
  }
  for (const LanePtr& l : t->lanes)
    if (l->param == param && !l->points.empty()) return k.add(drawAutomation(k.doc(), ids, track, l->id, points));
  if (points.size() < 2 || points.back().tick <= points.front().tick) return invalid("a stretch needs two points");
  for (size_t i = 0; i < points.size(); ++i) {
    PQ_DOC_TRY(checkTick(points[i].tick, "breakpoint"));
    if (i > 0 && points[i].tick < points[i - 1].tick) return invalid("the stretch goes back in time");
    points[i].curve = std::isfinite(points[i].curve) ? std::clamp(points[i].curve, -1.0f, 1.0f) : 0.0f;
  }
  const Device* d = memberOf(t->devices, block);
  const DeviceValue* knob = d != nullptr ? d->param(kValueParam) : nullptr;
  const auto held = static_cast<float>(knob != nullptr ? knob->value : 0.0);
  points.back().curve = 0.0f;
  if (points.front().value != held) points.insert(points.begin(), Breakpoint{points.front().tick, held, 0.0f, {}});
  if (points.back().value != held) points.push_back(Breakpoint{points.back().tick, held, 0.0f, {}});
  for (Breakpoint& b : points) b.id = ids.breakpoint();  // (in order: points on one tick are ordered by id)
  for (const LanePtr& l : t->lanes)
    if (l->param == param) return k.add(AddBreakpoints{track, l->id, std::move(points)});  // (an empty lane the user opened)
  auto lane = std::make_shared<AutomationLane>();
  lane->id = ids.lane();
  lane->param = param;
  lane->paramName = std::string(kValueParam);
  lane->points = std::move(points);
  return k.add(AddAutomationLane{track, std::move(lane)});
}

}  // namespace

EditResult mergeEqs(const Project& p, IdSource& ids, DeviceId eq) {
  const EqMerge m = eqMerge(p, eq);
  if (!m.into.valid()) return invalid("There is no EQ before this one.");
  if (!m.problem.empty()) return invalid(m.problem);
  Edit out = makeEdit("Merge EQs");
  Steps k(p);
  PQ_DOC_TRY(moveBands(k, ids, m.into, eq));
  out.devices.push_back(m.into);
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult GatheredEqs::after(EditResult then) const {
  if (!then) return then;
  std::vector<Command>& c = batchOf(*then).commands;
  c.insert(c.begin(), commands.begin(), commands.end());
  return then;
}

std::optional<GatheredEqs> gatherPaintEqs(const Project& p, IdSource& ids, const PaintTarget& target) {
  const Track* t = findTrackPtr(p, target.track);
  if (t == nullptr || t->frozen || std::count_if(t->devices.begin(), t->devices.end(), [](const DevicePtr& d) { return bandChainOf(*d) == 1; }) < 2) return std::nullopt;
  const Cables c(p, *t);
  const std::vector<PaintEq> all = eqsOf(c);
  const PaintEq* e = paintEqIn(all, target);
  if (e == nullptr) return std::nullopt;
  const std::vector<const PaintEq*> one = together(c, all, *e);
  if (one.size() < 2) return std::nullopt;
  Steps k(p);
  for (size_t i = 1; i < one.size(); ++i)
    if (!moveBands(k, ids, one.front()->id, one[i]->id)) return std::nullopt;  // (then what is painted goes where it was to go)
  if (findDevice(p, one.front()->id).device->setting(kEqPaintedSetting) == nullptr && !k.add(SetDeviceSetting{one.front()->id, std::string(kEqPaintedSetting), 1.0})) return std::nullopt;
  return GatheredEqs{k.doc(), PaintTarget{target.track, one.front()->id}, std::move(k.commands)};
}

EditResult ensurePaintEq(const Project& p, IdSource& ids, const PaintTarget& target) {
  if (std::string why = paintRefusal(p, target); !why.empty()) return invalid(std::move(why));
  Edit out = makeEdit("Add EQ");
  Steps k(p);
  const Result<DeviceId> eq = ensure(k, ids, target);
  if (!eq) return eq.error();
  out.devices.push_back(*eq);
  batchOf(out).commands = std::move(k.commands);
  return out;
}

EditResult paintBands(const Project& p, IdSource& ids, const PaintTarget& target, std::span<const PaintBandEdit> edits, std::string label) {
  if (std::string why = paintRefusal(p, target); !why.empty()) return invalid(std::move(why));
  if (std::any_of(edits.begin(), edits.end(), [](const PaintBandEdit& e) { return !e.band.valid() && !e.remove; }))
    if (const std::optional<GatheredEqs> one = gatherPaintEqs(p, ids, target))
      if (EditResult r = one->after(paintBandsThere(one->doc, ids, one->target, edits, label)); r.ok()) return r;  // (no room there: as they are)
  return paintBandsThere(p, ids, target, edits, std::move(label));
}

EditResult detail::paintBandsThere(const Project& p, IdSource& ids, const PaintTarget& target, std::span<const PaintBandEdit> edits, std::string label) {
  Edit out = makeEdit(std::move(label));
  Steps k(p);
  DeviceId eq = paintEqOf(p, target);
  if (!eq.valid()) {
    if (std::any_of(edits.begin(), edits.end(), [](const PaintBandEdit& e) { return e.band.valid(); })) return invalid("not a band of this EQ");
    if (edits.empty()) return out;
    const Result<DeviceId> made = ensure(k, ids, target);
    if (!made) return made.error();
    eq = *made;
  }
  out.devices.push_back(eq);
  for (const PaintBandEdit& e : edits) {
    for (const std::optional<double>& v : {e.hz, e.q, e.gainDb, e.thresholdDb})
      if (v && !std::isfinite(*v)) return invalid("a band's values are finite");
    DeviceId band = e.band;
    if (!band.valid()) {
      if (e.remove) return invalid("no band to remove");
      if (const std::optional<EqInfo> in = eqInfo(k.doc(), eq))
        for (const BandInfo& b : in->bands[0])
          if (const Device* d = findDevice(k.doc(), b.group).device; d != nullptr && d->setting(kBandSoloSetting) != nullptr) PQ_DOC_TRY(k.add(setBandSolo(k.doc(), b.group, false)));
      if (e.like.valid()) {
        if (const auto of = eqOfBand(k.doc(), e.like); !of || of->first.group != eq) return invalid("not a band of this EQ");
        const Result<DeviceId> copy = copyBand(k, ids, e.like);
        if (!copy) return copy.error();
        band = *copy;
      } else {
        const EditResult added = addBand(k.doc(), ids, eq, 0, e.type.value_or(4u), e.hz.value_or(1000.0), e.gainDb.value_or(0.0));
        PQ_DOC_TRY(k.add(added));
        band = added->devices.front();
      }
      if (e.strokes) PQ_DOC_TRY(k.add(SetDeviceSetting{band, std::string(kBandStrokesSetting), 1.0}));
    } else if (const auto of = eqOfBand(k.doc(), band); !of || of->first.group != eq) {
      return invalid("not a band of this EQ");
    }
    out.devices.push_back(band);
    if (e.remove) {
      PQ_DOC_TRY(k.add(removeBand(k.doc(), ids, band)));
      continue;
    }
    std::optional<BandInfo> b = bandInfo(k.doc(), band);
    if (e.band.valid() || e.like.valid()) {
      if (e.type) PQ_DOC_TRY(k.add(setBandType(k.doc(), band, *e.type)));
      if (e.hz) PQ_DOC_TRY(setUnits(k, b->frequency, std::clamp(*e.hz, 0.0, kBandMaxHz)));
      if (e.gainDb && b->gain.valid()) PQ_DOC_TRY(setUnits(k, b->gain, std::clamp(*e.gainDb, -24.0, 24.0)));
    }
    if (e.stages) PQ_DOC_TRY(k.add(setBandStages(k.doc(), band, *e.stages)));
    if (e.q && b->q.valid()) PQ_DOC_TRY(setUnits(k, b->q, std::clamp(*e.q, 0.1, 40.0)));
    if (e.dynamic) {
      PQ_DOC_TRY(k.add(setBandDynamic(k.doc(), ids, band, *e.dynamic)));
      b = bandInfo(k.doc(), band);
    }
    if (e.thresholdDb) {
      if (!b->threshold.valid()) return invalid("this band has no Threshold: it is not dynamic");
      PQ_DOC_TRY(setUnits(k, b->threshold, std::clamp(*e.thresholdDb, kBandThresholdMinDb, 0.0)));
    }
    for (const PaintStretch& s : e.stretches) {
      PQ_DOC_TRY(writeLane(k, ids, target.track, b->frequency, s.frequency));
      if (b->q.valid()) PQ_DOC_TRY(writeLane(k, ids, target.track, b->q, s.q));
      if (b->gain.valid()) PQ_DOC_TRY(writeLane(k, ids, target.track, b->gain, s.gain));
      for (const auto& [block, points, name] : {std::tuple{b->threshold, &s.threshold, "Threshold"}, std::tuple{b->ratio, &s.ratio, "Ratio"},
                                                std::tuple{b->attack, &s.attack, "Attack"}, std::tuple{b->release, &s.release, "Release"}}) {
        if (!points->empty() && !b->isDynamic) return invalid("this band has no " + std::string(name) + ": it is not dynamic");
        PQ_DOC_TRY(writeLane(k, ids, target.track, block, *points));
      }
    }
  }
  batchOf(out).commands = std::move(k.commands);
  return out;
}

}  // namespace ops
}  // namespace pq::doc
