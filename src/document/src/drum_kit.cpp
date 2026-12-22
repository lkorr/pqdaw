// DR.1: drum kits (pq/document/drum_kit.h).
#include "pq/document/drum_kit.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <unordered_map>

#include "edit_common.h"
#include "edit_paths.h"
#include "pq/document/meta.h"
#include "pq/document/groove.h"
#include "pq/dsp/curve.h"
#include "pq/engine/drum_seq.h"
#include "pq/meta/sampler.h"
#include "pq/document/edit_panels.h"

namespace pq::doc {

namespace {

constexpr std::string_view kRoleNames[kDrumRoleCount] = {"None", "Kick", "Snare", "Hat", "Open Hat", "Ride",
                                                         "Bell", "Tom",  "Perc",  "Shaker", "Crash"};

double settingOr(const Device& d, std::string_view name, double def) noexcept {
  const DeviceValue* v = d.setting(name);
  return v != nullptr ? v->value : def;
}

DrumRole roleOf(const Device& chain) noexcept {
  const double v = settingOr(chain, kDrumRoleSetting, 0.0);
  if (!(v >= 1.0 && v < static_cast<double>(kDrumRoleCount))) return DrumRole::None;
  return static_cast<DrumRole>(static_cast<uint8_t>(std::lround(v)));
}
uint32_t chokeOf(const Device& chain) noexcept {
  const double v = settingOr(chain, kChokeSetting, 0.0);
  if (!(v >= 1.0)) return 0;
  return static_cast<uint32_t>(std::min<long>(std::lround(v), static_cast<long>(kMaxChokeGroup)));
}

// A Pad Key block's key: its constant (the curve's value at its knob).
int32_t keyOf(const Device& d) {
  const DeviceValue* v = d.param(kValueParam);
  const dsp::Curve* c = d.curve(kValueParam);
  const double k = c != nullptr ? dsp::evalCurve(*c, v != nullptr ? v->value : 0.0) : 0.0;
  return static_cast<int32_t>(std::clamp<long>(std::lround(std::isfinite(k) ? k : 0.0), 0, 127));
}

bool isSamplerEngine(const Device& d) { return isMetaDevice(d) && metaDeviceType(d) == "sampler"; }

// The pads among `r`'s chains.
DrumKit kitOf(const Track& t, const RackInfo& r) {
  DrumKit kit;
  kit.rack = r.id;
  kit.parent = r.parent;
  kit.track = t.id;
  std::unordered_map<uint32_t, const Device*> byId;
  for (const DevicePtr& d : t.devices) byId[d->id.value] = d.get();
  // The chain a block sits in (at any depth): walk its groups up to a chain of the rack.
  auto chainOf = [&](const Device& d) -> const RackChain* {
    DeviceId g = d.group;
    for (uint32_t n = 0; g.valid() && n <= kMaxGroupDepth; ++n) {
      if (const RackChain* c = r.findChain(g)) return c;
      const auto it = byId.find(g.value);
      if (it == byId.end()) break;
      g = it->second->group;
    }
    return nullptr;
  };
  std::unordered_map<uint32_t, DrumPad> pads;  // by chain
  for (const DevicePtr& d : t.devices) {
    if (!isValueDevice(*d) || rackRole(*d) != RackRole::PadKey) continue;
    const RackChain* c = chainOf(*d);
    if (c == nullptr || pads.count(c->id.value) != 0) continue;  // (a chain's first Pad Key in list order)
    DrumPad p;
    p.chain = c->id;
    p.sampler = d->group;
    p.keyBlock = d->id;
    p.key = keyOf(*d);
    p.volume = c->volumeBlock;
    p.pan = c->panBlock;
    p.name = c->name;
    p.active = c->active && (c->solo || std::none_of(r.chains.begin(), r.chains.end(), [](const RackChain& x) { return x.solo; }));
    if (c->group != nullptr) {
      p.role = roleOf(*c->group);
      p.choke = chokeOf(*c->group);
    }
    pads.emplace(c->id.value, std::move(p));
  }
  if (pads.empty()) return kit;
  for (const DevicePtr& d : t.devices) {  // each pad's engine: the Sampler engine beside its Pad Key
    if (!isSamplerEngine(*d)) continue;
    for (auto& [id, p] : pads)
      if (!p.engine.valid() && d->group == p.sampler) {
        p.engine = d->id;
        const MetaInstance* m = d->metaAt("");
        p.sample = m != nullptr ? meta::samplerSample(m->data.get()) : 0u;
      }
  }
  for (const DevicePtr& d : t.devices) {  // DS.4: each pad's Pitch from notes group, inside its Sampler
    if (rackRole(*d) != RackRole::NotePitch) continue;
    for (auto& [id, p] : pads)
      if (!p.notePitch.valid() && d->group == p.sampler) {
        p.notePitch = d->id;
        p.notePitchOn = d->active;
      }
  }
  for (const RackChain& c : r.chains)
    if (const auto it = pads.find(c.id.value); it != pads.end()) kit.pads.push_back(std::move(it->second));
  return kit;
}

bool hasPadKey(const Track& t) {
  for (const DevicePtr& d : t.devices)
    if (isValueDevice(*d) && rackRole(*d) == RackRole::PadKey) return true;
  return false;
}

bool wordChar(char c) noexcept { return std::isalnum(static_cast<unsigned char>(c)) != 0; }

// Whether `word` stands in `name` (lower case): no letter right before it; after it no letter either for a short word
// ("hh2" and "sd 1" say it, "shhh" and "sdcard" do not), any letter for a word of four letters or more ("kickdrum",
// "snares").
bool says(std::string_view name, std::string_view word) noexcept {
  for (size_t at = name.find(word); at != std::string_view::npos; at = name.find(word, at + 1)) {
    const bool before = at == 0 || !std::isalpha(static_cast<unsigned char>(name[at - 1]));
    const size_t end = at + word.size();
    const bool after = end >= name.size() || !std::isalpha(static_cast<unsigned char>(name[end])) || word.size() >= 4;
    if (before && after) return true;
  }
  return false;
}

}  // namespace

std::string_view drumRoleName(DrumRole r) noexcept {
  const auto i = static_cast<size_t>(r);
  return i < kDrumRoleCount ? kRoleNames[i] : kRoleNames[0];
}

DrumRole guessDrumRole(std::string_view fileName) noexcept {
  std::string n;
  {
    const size_t slash = fileName.find_last_of("/\\");
    std::string_view base = slash == std::string_view::npos ? fileName : fileName.substr(slash + 1);
    if (const size_t dot = base.rfind('.'); dot != std::string_view::npos && dot > 0) base = base.substr(0, dot);
    n.reserve(base.size());
    for (const char c : base) n.push_back(wordChar(c) ? static_cast<char>(std::tolower(static_cast<unsigned char>(c))) : ' ');
  }
  struct Rule {
    DrumRole role;
    std::initializer_list<std::string_view> words;
  };
  // In this order: "open hat" is an open hat (not a hat), "ride bell" a bell, "rimshot snare" a snare.
  const Rule rules[] = {
      {DrumRole::OpenHat, {"open", "oh", "ohh", "openhat"}},
      {DrumRole::Hat, {"hat", "hats", "hh", "hihat", "hihats", "closed", "chh", "ch"}},
      {DrumRole::Kick, {"kick", "kicks", "bd", "bassdrum", "kik"}},
      {DrumRole::Snare, {"snare", "snares", "sd", "snr"}},
      {DrumRole::Bell, {"bell"}},
      {DrumRole::Ride, {"ride", "rides"}},
      {DrumRole::Crash, {"crash", "crashes"}},
      {DrumRole::Tom, {"tom", "toms"}},
      {DrumRole::Shaker, {"shaker", "shakers", "shake"}},
      {DrumRole::Perc, {"perc", "percussion", "clap", "claps", "rim", "rimshot", "conga", "bongo", "cowbell", "clave", "tamb",
                        "tambourine"}},
  };
  if (says(n, "cowbell")) return DrumRole::Perc;  // (not a Bell)
  for (const Rule& r : rules)
    for (const std::string_view w : r.words)
      if (says(n, w)) return r.role;
  return DrumRole::None;
}

const DrumPad* DrumKit::pad(DeviceId chain) const noexcept {
  for (const DrumPad& p : pads)
    if (p.chain == chain) return &p;
  return nullptr;
}
bool DrumKit::tagged() const noexcept {
  return std::any_of(pads.begin(), pads.end(), [](const DrumPad& p) { return p.role != DrumRole::None; });
}
bool DrumKit::pitchFromNotes() const noexcept {
  return std::any_of(pads.begin(), pads.end(), [](const DrumPad& p) { return p.notePitch.valid() && p.notePitchOn; });
}

std::vector<DrumKit> drumKits(const Project& p, const Track& t) {
  std::vector<DrumKit> out;
  if (!hasPadKey(t)) return out;  // (most tracks: one pass over the list, no rack derivation)
  for (const RackInfo& r : findRacks(p, t)) {
    DrumKit k = kitOf(t, r);
    if (!k.pads.empty()) out.push_back(std::move(k));
  }
  return out;
}

std::optional<DrumKit> drumKitOf(const Project& p, DeviceId group) {
  const DeviceLoc loc = findDevice(p, group);
  if (loc.device == nullptr || loc.track == nullptr) return std::nullopt;
  std::vector<DrumKit> kits = drumKits(p, *loc.track);
  for (DrumKit& k : kits)
    if (k.parent == group) return std::move(k);
  for (DrumKit& k : kits)
    if (k.pad(group) != nullptr) return std::move(k);
  return std::nullopt;
}

DrumRoleKeys drumRoleKeys(const Project& p, TrackId track, DeviceId device) {
  DrumRoleKeys out;
  const Track* t = findTrackPtr(p, track);
  if (t == nullptr) return out;
  auto indexOf = [&](DeviceId id) -> size_t {
    for (size_t i = 0; i < t->devices.size(); ++i)
      if (t->devices[i]->id == id) return i;
    return t->devices.size();
  };
  const size_t from = device.valid() ? indexOf(device) : t->devices.size();
  const std::vector<DrumKit> kits = drumKits(p, *t);
  const DrumKit* pick = nullptr;
  size_t pickAt = 0;
  for (const DrumKit& k : kits) {
    if (!k.tagged()) continue;
    const size_t at = indexOf(k.parent.valid() ? k.parent : k.pads.front().chain);  // (a Drum Sampler: its group)
    const bool after = from < t->devices.size() && at > from;
    // The first one after `device`; with none after it (or no device), the first in the list.
    const bool pickAfter = pick != nullptr && from < t->devices.size() && pickAt > from;
    if (pick == nullptr || (after && (!pickAfter || at < pickAt)) || (!after && !pickAfter && at < pickAt)) {
      pick = &k;
      pickAt = at;
    }
  }
  if (pick == nullptr) return out;
  out.rack = pick->rack;
  for (const DrumPad& pad : pick->pads)
    if (pad.role != DrumRole::None && pad.sample != 0 && pad.active) out.keys[static_cast<size_t>(pad.role)].push_back(pad.key);
  return out;
}

std::optional<DrumKit> drumKitAfter(const Project& p, TrackId track, DeviceId device) {  // DS.4
  const DrumRoleKeys keys = drumRoleKeys(p, track, device);
  const Track* t = findTrackPtr(p, track);
  if (keys.empty() || t == nullptr) return std::nullopt;
  for (DrumKit& k : drumKits(p, *t))
    if (k.rack == keys.rack) return std::move(k);
  return std::nullopt;
}

std::shared_ptr<const engine::DrumSeqImage> drumSeqImage(const Project& p, TrackId track, DeviceId device) {  // DR.3
  auto im = std::make_shared<engine::DrumSeqImage>();
  // ---- the kit ----
  const DrumRoleKeys keys = drumRoleKeys(p, track, device);
  auto first = [&](DrumRole r) -> int16_t {
    const std::vector<int32_t>& k = keys.of(r);
    return k.empty() || k.front() < 0 || k.front() > 127 ? static_cast<int16_t>(-1) : static_cast<int16_t>(k.front());
  };
  auto put = [&](engine::DrumRole to, int16_t key) { im->kit.key[static_cast<size_t>(to)] = key; };
  put(engine::DrumRole::Kick, first(DrumRole::Kick));
  put(engine::DrumRole::Snare, first(DrumRole::Snare));
  put(engine::DrumRole::Hat, first(DrumRole::Hat));
  put(engine::DrumRole::OpenHat, first(DrumRole::OpenHat));
  put(engine::DrumRole::Ride, first(DrumRole::Ride));
  put(engine::DrumRole::Bell, first(DrumRole::Bell));
  put(engine::DrumRole::Shaker, first(DrumRole::Shaker));
  put(engine::DrumRole::Crash, first(DrumRole::Crash));
  put(engine::DrumRole::Perc, first(DrumRole::Perc));
  if (const std::vector<int32_t>& perc = keys.of(DrumRole::Perc); perc.size() >= 2 && perc[1] >= 0 && perc[1] <= 127)
    put(engine::DrumRole::Perc2, static_cast<int16_t>(perc[1]));
  std::vector<int32_t> toms = keys.of(DrumRole::Tom);  // in pad order: the first Tom pad is the highest tom
  std::erase_if(toms, [](int32_t k) { return k < 0 || k > 127; });
  for (size_t i = 0; i < toms.size() && i < engine::kDrumSeqMaxToms; ++i) {
    im->kit.tomKey[i] = static_cast<int16_t>(toms[i]);
    im->kit.toms = static_cast<uint8_t>(i + 1);
  }
  // ---- the groove sections (GL.5: the groove the track uses, when it plays; sorted by start) ----
  if (const GrooveSlot* gs = trackGroove(p, track); gs != nullptr && gs->enabled)
    for (const GrooveSection& r : gs->sections) {
      // GL.6: the steps are the section's metric grid — its N beats × n sub-beats (grooveLayersFigure), the beats the
      // frame's (the kick / snare groups are N's, not the signature's)
      if (r.range.end <= r.range.start) continue;
      const GrooveFigure f = grooveLayersFigure(r.groove);
      if (f.period < 2 || f.n < 1 || f.n > engine::kDrumMaxSteps) continue;
      engine::DrumSeqSection s;
      s.start = r.range.start;
      s.end = r.range.end;
      s.period = f.period;
      s.n = f.n;
      s.beats = f.beats;
      s.sub = f.sub;
      for (int32_t k = 0; k < f.n; ++k) {
        s.src[static_cast<size_t>(k)] = f.src[static_cast<size_t>(k)];
        s.cls[static_cast<size_t>(k)] = f.cls[static_cast<size_t>(k)];  // as the step sounds (grooveFigure decides)
      }
      im->sections.push_back(s);
    }
  return im;
}

std::shared_ptr<const std::array<uint8_t, 128>> drumChokeTable(const Project& p, const Track& t) {
  bool any = false;
  for (const DevicePtr& d : t.devices) any = any || (isGroupDevice(*d) && chokeOf(*d) != 0);
  if (!any) return nullptr;
  std::array<uint8_t, 128> table{};
  any = false;
  for (const DrumKit& k : drumKits(p, t))
    for (const DrumPad& pad : k.pads)
      if (pad.choke != 0 && pad.key >= 0 && pad.key < 128) {
        table[static_cast<size_t>(pad.key)] = static_cast<uint8_t>(pad.choke);
        any = true;
      }
  return any ? std::make_shared<const std::array<uint8_t, 128>>(table) : nullptr;
}

namespace ops {

using namespace detail;

namespace {

struct PadAt {
  const Track* track = nullptr;
  DrumPad pad;
};
Result<PadAt> padAt(const Project& p, DeviceId chain) {
  const DeviceLoc d = findDevice(p, chain);
  if (d.device == nullptr || d.track == nullptr) return notFound("pad not found");
  for (const DrumKit& k : drumKits(p, *d.track))
    if (const DrumPad* pad = k.pad(chain)) return PadAt{d.track, *pad};
  return invalid("not a drum pad: a pad is a rack chain holding a Pad Key (drum_kit.h)");
}

std::optional<double> stored(uint32_t v) { return v == 0 ? std::nullopt : std::optional<double>(static_cast<double>(v)); }

// The role's commands on `k` (the pad as it is in `pad`).
Status roleSteps(Steps& k, const DrumPad& pad, DrumRole role) {
  if (pad.role != role) PQ_DOC_TRY(k.add(SetDeviceSetting{pad.chain, std::string(kDrumRoleSetting), stored(static_cast<uint32_t>(role))}));
  const bool hat = role == DrumRole::Hat || role == DrumRole::OpenHat;
  const bool wasHat = pad.role == DrumRole::Hat || pad.role == DrumRole::OpenHat;
  if (hat && pad.choke == 0) PQ_DOC_TRY(k.add(SetDeviceSetting{pad.chain, std::string(kChokeSetting), stored(kHatChokeGroup)}));
  if (!hat && wasHat && pad.choke == kHatChokeGroup)
    PQ_DOC_TRY(k.add(SetDeviceSetting{pad.chain, std::string(kChokeSetting), std::nullopt}));
  return ok();
}

}  // namespace

EditResult setDrumRole(const Project& p, DeviceId chain, DrumRole role) {
  Result<PadAt> at = padAt(p, chain);
  if (!at) return std::move(at).error();
  if (static_cast<uint32_t>(role) >= kDrumRoleCount) return invalid("not a drum role");
  Edit e = makeEdit("Set Pad Role");
  e.devices.push_back(chain);
  e.tracks.push_back(at->track->id);
  Steps k(p);
  PQ_DOC_TRY(roleSteps(k, at->pad, role));
  batchOf(e).commands = std::move(k.commands);
  return e;
}

EditResult setDrumChoke(const Project& p, DeviceId chain, uint32_t group) {
  Result<PadAt> at = padAt(p, chain);
  if (!at) return std::move(at).error();
  if (group > kMaxChokeGroup) return invalid("a choke group is 0 (none) … " + std::to_string(kMaxChokeGroup));
  Edit e = makeEdit("Set Pad Choke");
  e.devices.push_back(chain);
  e.tracks.push_back(at->track->id);
  if (at->pad.choke == group) return e;
  batchOf(e).commands.push_back(SetDeviceSetting{chain, std::string(kChokeSetting), stored(group)});
  return e;
}

EditResult setDrumPadKey(const Project& p, DeviceId chain, int32_t key) {
  Result<PadAt> at = padAt(p, chain);
  if (!at) return std::move(at).error();
  if (key < 0 || key > 127) return invalid("a pad key is 0 … 127");
  Edit e = makeEdit("Set Pad Key");
  e.devices.push_back(chain);
  e.tracks.push_back(at->track->id);
  if (at->pad.key == key) return e;
  const double v = static_cast<double>(key);
  batchOf(e).commands.push_back(
      SetParamCurve{at->pad.keyBlock, std::string(kValueParam), dsp::curvePreset(dsp::CurvePreset::Linear, v, v), true});
  return e;
}

EditResult setDrumPitchFromNotes(const Project& p, DeviceId group, bool on) {  // DS.4
  const std::optional<DrumKit> kit = drumKitOf(p, group);
  if (!kit) return invalid("not a Drum Sampler or a pad of one");
  Edit e = makeEdit(on ? "Pitch From Notes On" : "Pitch From Notes Off");
  e.devices.push_back(group);
  e.tracks.push_back(kit->track);
  bool any = false;
  for (const DrumPad& pad : kit->pads) {
    if (!pad.notePitch.valid()) continue;
    any = true;
    if (pad.notePitchOn != on) batchOf(e).commands.push_back(SetDeviceActive{pad.notePitch, on});
  }
  if (!any) return invalid("this kit's pads have no Pitch from notes (a Drum Sampler's pads have it)");
  return e;
}

EditResult setDrumSeqPitch(const Project& p, DeviceId seq, std::string param, double position) {  // DS.4
  EditResult r = setDeviceParam(p, seq, std::move(param), position);
  if (!r) return r;
  Edit e = std::move(*r);
  batchOf(e).label = "Set Drum Pitch";
  const DeviceLoc loc = findDevice(p, seq);
  if (loc.track == nullptr) return e;
  const std::optional<DrumKit> kit = drumKitAfter(p, loc.track->id, seq);
  if (!kit || kit->pitchFromNotes()) return e;
  for (const DrumPad& pad : kit->pads)
    if (pad.notePitch.valid()) batchOf(e).commands.push_back(SetDeviceActive{pad.notePitch, true});
  return e;
}

EditResult namePadFromFile(const Project& p, DeviceId chain, std::string_view fileName) {
  Result<PadAt> at = padAt(p, chain);
  if (!at) return std::move(at).error();
  Edit e = makeEdit("Name Pad");
  e.devices.push_back(chain);
  e.tracks.push_back(at->track->id);
  Steps k(p);
  std::string name(fileName);
  if (const size_t slash = name.find_last_of("/\\"); slash != std::string::npos) name.erase(0, slash + 1);
  if (const size_t dot = name.rfind('.'); dot != std::string::npos && dot > 0) name.erase(dot);
  if (!name.empty() && name != at->pad.name) PQ_DOC_TRY(k.add(RenameDevice{chain, name}));
  // a guess fills an EMPTY tag only: a role the pad already has (the user's, a preset's) stays
  if (const DrumRole guess = guessDrumRole(fileName); guess != DrumRole::None && at->pad.role == DrumRole::None)
    PQ_DOC_TRY(roleSteps(k, at->pad, guess));
  batchOf(e).commands = std::move(k.commands);
  return e;
}

}  // namespace ops

}  // namespace pq::doc
