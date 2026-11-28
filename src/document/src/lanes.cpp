// FD.2: the estimated width of every wire (pq/document/lanes.h).
#include "pq/document/lanes.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>

#include "pq/document/model.h"
#include "pq/graph/infer.h"
#include "pq/meta/registry.h"
#include "pq/meta/type.h"

namespace pq::doc {

uint16_t LaneWidths::of(WireId w) const noexcept {
  const auto it = std::lower_bound(wide.begin(), wide.end(), w, [](const auto& a, WireId b) { return a.first < b; });
  return it != wide.end() && it->first == w ? it->second : uint16_t{0};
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
// "8 lanes", "a stereo signal", "a mono signal".
std::string cableText(uint32_t w) {
  return w == 1 ? "a mono signal" : w == 2 ? "a stereo signal" : std::to_string(w) + " lanes";
}

}  // namespace

std::string laneRefusal(std::string_view message) {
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
  if (meet) {
    return cableText(std::max(a, b)) + " and " + cableText(std::min(a, b)) +
           " meet here: only a mono signal joins a lane cable (fan the other out with Lanes, or merge the lanes first)";
  }
  const std::string head = a > 2 ? cableText(a) : std::string(a == 2 ? "A stereo signal" : "A mono signal");
  if (b == 2) return head + " into a stereo input: merge the lanes first (a Merge module)";
  if (b == 1) return head + " into a mono input: merge the lanes first (Merge), or take one lane (Unpack)";
  return head + " into a module set to " + std::to_string(b) + " lanes: " +
         (a > 2 ? "set its lane count to " + std::to_string(a) : std::string("fan the signal out first (Lanes), or set its lane count to 2"));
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
  DeviceId id;
  bool control = false;  // a value block: the wires into it drive its control (lower.h "Lane cables": the rule below)
  uint32_t track = 0;    // its track's id
  uint16_t in = 1, out = 1;  // Group: what reaches its main input / its Out terminal; the others: `out`
  uint32_t firstWire = 0, wireCount = 0;  // into `into`: the wires into it
};

// The widths (laneWidths) and, with `ahead`, the lane count a signal into `aheadTo`.`aheadParam` meets (laneWidthAhead).
LaneWidths solve(const Project& p, DeviceId aheadTo, std::string_view aheadParam, uint32_t* ahead) {
  LaneWidths result;
  if (ahead != nullptr) *ahead = 0;
  const WireList& wires = wiresOf(p);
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
  if (!any) return result;

  std::vector<Dev> devs;
  std::unordered_map<uint32_t, uint32_t> indexOf;  // device id → devs
  std::unordered_map<uint32_t, bool> midi;         // track id → a MIDI track
  forEachTrack(p, [&](const Track& t, const Track*) {
    midi.emplace(t.id.value, t.kind == TrackKind::Midi);
    for (const DevicePtr& dp : t.devices) {
      const Device& d = *dp;
      Dev x;
      x.active = d.active;
      x.id = d.id;
      x.track = t.id.value;
      if (isGroupDevice(d)) {
        x.rule = Rule::Group;
      } else if (isAtomDevice(d)) {
        const std::string_view atom = atomDeviceName(d);
        if (atom == "pack") {
          x.rule = Rule::Pack;
        } else if (atom == "channel") {
          x.rule = Rule::Fixed;  // (1)
          x.takes = static_cast<uint16_t>(channelIndex(d) + 1);
        }
      } else if (isValueDevice(d)) {
        x.rule = Rule::Join;
        x.control = true;
      } else if (isMetaDevice(d)) {
        // A native engine: its first output's declared width (the lowering's takesMid rule: Noise, the Sampler), or —
        // inferred: the Wavetable, the Envelope, the analysers run per channel — what reaches it.
        const meta::Type* type = meta::findType(metaDeviceType(d));
        const bool inferred = type != nullptr && !type->outputs.empty() && type->outputs.front().width == graph::kWidthInfer;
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
      }
      indexOf.emplace(d.id.value, static_cast<uint32_t>(devs.size()));
      devs.push_back(x);
    }
  });
  auto devOf = [&](DeviceId id) -> uint32_t {
    const auto it = id.valid() ? indexOf.find(id.value) : indexOf.end();
    return it != indexOf.end() ? it->second : graph::kNone;
  };
  // The wires by target device (CSR), and by source device (who to look at again when a width grows).
  const uint32_t nw = static_cast<uint32_t>(wires.size());
  std::vector<uint32_t> to(nw, graph::kNone), from(nw, graph::kNone);
  for (uint32_t i = 0; i < nw; ++i) {
    to[i] = devOf(wires[i].to);
    from[i] = wires[i].fromNoteSource() || wires[i].fromMixerOut() ? graph::kNone : devOf(wires[i].from);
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
  // What wire i brings to device `d`. Into a CONTROL (a value block's) the lowering gives a lane cable's every lane, but
  // of a mono or stereo signal the first channel, and across tracks always the first (lower.h "Lane cables"): so a
  // stereo signal fed back into a control of the block that made it (a Utility's output into its Gain) stays what it is.
  auto arriving = [&](uint32_t i, const Dev& d) -> uint16_t {
    const uint16_t w = carried(i);
    if (!d.control) return w;
    const bool cross = from[i] != graph::kNone && devs[from[i]].track != d.track;
    return w > graph::kWidthStereo && !cross ? w : graph::kWidthMono;
  };
  auto cap = [](uint32_t w) { return static_cast<uint16_t>(std::min<uint32_t>(w, graph::kMaxWidth)); };
  // One device's widths from the wires into it; true when one grew.
  auto update = [&](Dev& d) {
    uint16_t in = d.in, out = d.out;
    switch (d.rule) {
      case Rule::Fixed: return false;
      case Rule::Join:
        for (uint32_t k = 0; k < d.wireCount; ++k) out = std::max(out, arriving(into[d.firstWire + k], d));
        break;
      case Rule::Group:
        for (uint32_t k = 0; k < d.wireCount; ++k) {
          const uint32_t i = into[d.firstWire + k];
          if (wires[i].param == kGroupOutPort) out = std::max(out, carried(i));
          else in = std::max(in, carried(i));
        }
        if (!d.active) out = std::max(out, in);  // switched off: what reaches it passes on
        break;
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
    const bool grew = in != d.in || out != d.out;
    d.in = in, d.out = out;
    return grew;
  };
  std::vector<uint32_t> todo;
  std::vector<uint8_t> queued(devs.size(), 1);
  todo.reserve(devs.size());
  for (uint32_t k = static_cast<uint32_t>(devs.size()); k-- > 0;) todo.push_back(k);
  while (!todo.empty()) {
    const uint32_t k = todo.back();
    todo.pop_back();
    queued[k] = 0;
    if (!update(devs[k])) continue;
    for (uint32_t j = outBegin[k]; j < outBegin[k + 1]; ++j)
      if (const uint32_t next = to[outOf[j]]; next != graph::kNone && queued[next] == 0) {
        queued[next] = 1;
        todo.push_back(next);
      }
  }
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
    uint32_t found = 0;
    bool clash = false;
    for (size_t at = 0; at < todoAhead.size() && at < kAheadDepth; ++at) {
      const auto [k, atOut] = todoAhead[at];
      const Dev& d = devs[k];
      if (d.rule == Rule::Fixed || d.rule == Rule::Pack) continue;  // a channel pick, a fixed-width block, a lane of a pack
      const bool group = d.rule == Rule::Group;
      if (!d.active && !group) continue;
      const uint16_t width = group && !atOut ? d.in : d.out;
      if (width > graph::kWidthStereo) {
        clash = clash || (found != 0 && found != width);
        found = width;
        continue;
      }
      if (width == graph::kWidthStereo) continue;  // a stereo signal: no lane cable to follow
      for (uint32_t j = outBegin[k]; j < outBegin[k + 1]; ++j) {
        const Wire& w = wires[outOf[j]];
        if (group && (w.port == kGroupInPort) == atOut) continue;  // (the other side of the group)
        if (to[outOf[j]] != graph::kNone) push(to[outOf[j]], w.param == kGroupOutPort);
      }
    }
    *ahead = clash ? 0u : found;
  }
  for (uint32_t i = 0; i < nw; ++i)
    if (const uint16_t w = carried(i); w > graph::kWidthStereo) result.wide.emplace_back(wires[i].id, w);
  // (the wire list is sorted by id)
  // The bound groups: every cable out of the In terminal ends on a channel block, a declared-width engine or (FD.4) the
  // main input of a group inside that is itself such a group (the Matrix: its In feeds its first Mix stage, whose In
  // feeds only channel blocks), and what reaches the main input is neither mono nor that wide.
  // What group k's In takes: 0 = any width, else the channel count its inside reads (memoised; nesting is a tree).
  std::vector<uint16_t> takesIn(devs.size(), uint16_t{0xFFFE});  // 0xFFFE: not computed yet
  auto groupTakes = [&](auto&& self, uint32_t k, uint32_t depth) -> uint16_t {
    if (takesIn[k] != 0xFFFE) return takesIn[k];
    takesIn[k] = 0;  // (a cycle of groups feeding each other's main input from their In: any width)
    uint16_t n = 0;
    bool all = true, anyOut = false;
    for (uint32_t j = outBegin[k]; j < outBegin[k + 1] && all; ++j) {
      const Wire& w = wires[outOf[j]];
      if (w.port != kGroupInPort) continue;
      const uint32_t t = to[outOf[j]];
      uint16_t takes = t != graph::kNone ? devs[t].takes : uint16_t{0};
      if (t != graph::kNone && devs[t].rule == Rule::Group && devs[t].active && w.param == kMainPort && depth < 16)
        takes = self(self, t, depth + 1);
      anyOut = true;
      if (takes == 0) all = false;
      else n = std::max<uint16_t>(n, takes == Dev::kEngine ? graph::kWidthStereo : takes);
    }
    return takesIn[k] = all && anyOut && n >= graph::kWidthStereo ? n : uint16_t{0};
  };
  for (uint32_t k = 0; k < devs.size(); ++k) {
    const Dev& g = devs[k];
    if (g.rule != Rule::Group || !g.active || g.in <= graph::kWidthMono) continue;
    const uint16_t n = groupTakes(groupTakes, k, 0);
    if (n != 0 && g.in != n) result.bound.emplace_back(g.id, n);
  }
  std::sort(result.bound.begin(), result.bound.end());
  return result;
}

}  // namespace

LaneWidths laneWidths(const Project& p) { return solve(p, {}, {}, nullptr); }

uint32_t laneWidthAhead(const Project& p, DeviceId to, std::string_view param) {
  uint32_t ahead = 0;
  (void)solve(p, to, param, &ahead);
  return ahead;
}

}  // namespace pq::doc
