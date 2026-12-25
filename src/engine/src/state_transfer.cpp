#include "pq/engine/state_transfer.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <unordered_map>

#include "pq/dsp/atoms.h"

namespace pq::engine {

namespace {

struct EntryKey {
  uint64_t key;
  uint16_t channel;
  graph::Poly arena;
  bool operator==(const EntryKey&) const = default;
};

struct EntryKeyHash {
  size_t operator()(const EntryKey& k) const noexcept {
    uint64_t h = k.key ^ (static_cast<uint64_t>(k.channel) << 48) ^ (static_cast<uint64_t>(k.arena) << 63);
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return static_cast<size_t>(h);
  }
};

// Sorts by destination and merges ranges that are contiguous in both arenas.
void coalesce(std::vector<StateCopy>& v) {
  std::sort(v.begin(), v.end(), [](const StateCopy& a, const StateCopy& b) { return a.dst < b.dst; });
  size_t out = 0;
  for (size_t i = 0; i < v.size(); ++i) {
    if (out > 0 && v[out - 1].src + v[out - 1].size == v[i].src && v[out - 1].dst + v[out - 1].size == v[i].dst) {
      v[out - 1].size += v[i].size;
      continue;
    }
    v[out++] = v[i];
  }
  v.resize(out);
}

}  // namespace

Result<TransferPlan> buildTransferPlan(const graph::StateLayout& from, const StateArena& fromArena,
                                       const graph::StateLayout& to, const StateArena& toArena, std::span<const uint8_t> anew) {
  auto bad = [](const std::string& m) { return Error{ErrorCode::InvalidArgument, "state transfer: " + m, {}}; };
  const bool voiceOk = fromArena.voice != nullptr && toArena.voice != nullptr && fromArena.voiceGroups > 0 &&
                       toArena.voiceGroups > 0;
  auto fits = [](const graph::StateEntry& e, const graph::StateLayout& L, const StateArena& A) {
    const uint64_t end = static_cast<uint64_t>(e.offset) + e.size;
    if (e.side) {  // TX.smooth-fix1: the ramp side table
      if (e.arena == graph::Poly::Global) return end <= L.sideGlobalBytes;
      return end <= L.sideVoiceBytes && (A.sideVoice == nullptr || end <= A.sideVoiceStride);
    }
    if (e.arena == graph::Poly::Global) return end <= L.globalBytes;
    return end <= L.voiceBytes && (A.voice == nullptr || end <= A.voiceStride);
  };
  std::unordered_map<EntryKey, uint32_t, EntryKeyHash> old;
  old.reserve(from.entries.size() * 2);
  for (uint32_t i = 0; i < from.entries.size(); ++i) {
    const graph::StateEntry& e = from.entries[i];
    if (!fits(e, from, fromArena)) return bad("old layout entry outside its arena");
    old.try_emplace(EntryKey{e.key, e.channel, e.arena}, i);
  }
  TransferPlan plan;
  plan.voiceGroups = voiceOk ? std::min(fromArena.voiceGroups, toArena.voiceGroups) : 0u;
  std::vector<uint8_t> used(from.entries.size(), 0);
  for (size_t n = 0; n < to.entries.size(); ++n) {
    const graph::StateEntry& e = to.entries[n];
    if (!fits(e, to, toArena)) return bad("new layout entry outside its arena");
    const auto it = old.find(EntryKey{e.key, e.channel, e.arena});
    if (it == old.end() || (n < anew.size() && anew[n] != 0)) {
      ++plan.fresh;
      continue;
    }
    const graph::StateEntry& o = from.entries[it->second];
    if (!(o.tag == e.tag) || o.size != e.size || o.side != e.side || used[it->second]) {
      ++plan.mismatched;
      continue;
    }
    used[it->second] = 1;
    ++plan.matched;
    if (e.size == 0) continue;
    if (e.side) {
      if (e.arena == graph::Poly::Global) plan.sideGlobal.push_back({o.offset, e.offset, e.size});
      else if (voiceOk) plan.sideVoice.push_back({o.offset, e.offset, e.size});
      continue;
    }
    if (e.arena == graph::Poly::Global) {
      plan.global.push_back({o.offset, e.offset, e.size});
      plan.globalBytes += e.size;
    } else if (voiceOk) {
      plan.voice.push_back({o.offset, e.offset, e.size});
      plan.voiceBytes += e.size;
    }
  }
  for (uint8_t u : used) plan.dropped += u ? 0u : 1u;
  coalesce(plan.global);
  coalesce(plan.voice);
  coalesce(plan.sideGlobal);
  coalesce(plan.sideVoice);
  return plan;
}

std::vector<uint8_t> statesFollowing(const graph::Schedule& s, std::span<const uint8_t> params) {
  using Kind = graph::Operand::Kind;
  std::vector<uint8_t> out(s.state.entries.size(), 0), buffer(s.buffers.size(), 0);  // (a buffer: as the last op that wrote it left it)
  const auto follows = [&](const graph::Operand& x) -> uint8_t {
    return x.kind == Kind::Param ? (x.index < params.size() ? params[x.index] : uint8_t{0}) : x.kind == Kind::Buffer ? buffer[x.index] : uint8_t{0};
  };
  for (const graph::Op& op : s.ops) {
    const std::span<const graph::Operand> in = s.inputs(op);
    uint8_t any = 0;
    for (const graph::Operand& x : in) any |= follows(x);
    if (op.kind == graph::OpKind::Kernel && op.state != graph::kNone) {
      if (op.kernel == dsp::Atom::ParamRamp) out[op.state] = any;
      if ((op.kernel == dsp::Atom::Gain || op.kernel == dsp::Atom::GainAdd) && in.back().kind == Kind::Const && s.constants[in.back().index].value != 0.0f)
        out[op.state] = follows(in[op.kernel == dsp::Atom::Gain ? 1 : 2]);  // (its `start` is set: gain (x, g, time, start), gain_add (acc, x, g, …))
    }
    for (const graph::Operand& x : s.outputsOf(op))
      if (x.kind == Kind::Buffer) buffer[x.index] = any;
  }
  return out;
}

void executeTransfer(const TransferPlan& plan, const StateArena& from, const StateArena& to,
                     const uint32_t* groupMask, uint32_t maxGroups) noexcept {  // RT-safe
  if (from.global != nullptr && to.global != nullptr)
    for (const StateCopy& c : plan.global) std::memcpy(to.global + c.dst, from.global + c.src, c.size);
  if (from.sideGlobal != nullptr && to.sideGlobal != nullptr)
    for (const StateCopy& c : plan.sideGlobal) std::memcpy(to.sideGlobal + c.dst, from.sideGlobal + c.src, c.size);
  const uint32_t groups = std::min({plan.voiceGroups, from.voiceGroups, to.voiceGroups, maxGroups});
  const bool voice = !plan.voice.empty() && from.voice != nullptr && to.voice != nullptr;
  const bool side = !plan.sideVoice.empty() && from.sideVoice != nullptr && to.sideVoice != nullptr;
  for (uint32_t g = 0; g < groups && (voice || side); ++g) {
    if (groupMask != nullptr && groupMask[g] == 0) continue;
    if (voice) {
      const std::byte* src = from.voice + static_cast<size_t>(g) * from.voiceStride;
      std::byte* dst = to.voice + static_cast<size_t>(g) * to.voiceStride;
      for (const StateCopy& c : plan.voice) std::memcpy(dst + c.dst, src + c.src, c.size);
    }
    if (side) {
      const std::byte* src = from.sideVoice + static_cast<size_t>(g) * from.sideVoiceStride;
      std::byte* dst = to.sideVoice + static_cast<size_t>(g) * to.sideVoiceStride;
      for (const StateCopy& c : plan.sideVoice) std::memcpy(dst + c.dst, src + c.src, c.size);
    }
  }
}

void initStateEntry(const graph::StateEntry& e, std::byte* p, uint32_t group) noexcept {  // RT-safe
  if (p == nullptr) return;
  if (e.tag.kernel == graph::StateTag::kSolveGuess) {
    std::memset(p, 0, e.size);
    return;
  }
  const auto atom = static_cast<dsp::Atom>(e.tag.kernel);
  if (e.arena == graph::Poly::Global) {
    dsp::initState(atom, p, e.init);
    return;
  }
  dsp::StateInit init = e.init;
  // Voice groups get distinct noise: the group index is mixed into the seed (lanes are mixed by dsp).
  if (atom == dsp::Atom::Noise) init.seed += group * 0x9E3779B9u;
  init.voiceGroup = group;  // TMM.2: wavetable_pos / voice_tap write their group's tap record
  dsp::initState(atom, p, init);
}

ResetCount executeReset(const graph::StateLayout& layout, std::span<const uint64_t> keys, const StateArena& arena) noexcept {  // RT-safe
  ResetCount n;
  for (const graph::StateEntry& e : layout.entries) {
    if (e.side || !std::binary_search(keys.begin(), keys.end(), e.key)) continue;
    if (e.arena == graph::Poly::Global) {
      if (arena.global == nullptr) continue;
      initStateEntry(e, arena.global + e.offset, 0);
      n.bytes += e.size;
    } else {
      if (arena.voice == nullptr) continue;
      for (uint32_t g = 0; g < arena.voiceGroups; ++g)
        initStateEntry(e, arena.voice + static_cast<size_t>(g) * arena.voiceStride + e.offset, g);
      n.bytes += static_cast<uint64_t>(e.size) * arena.voiceGroups;
    }
    ++n.entries;
  }
  return n;
}

void resetArena(const graph::StateLayout& layout, const StateArena& arena) noexcept {
  for (const graph::StateEntry& e : layout.entries) {
    if (e.side) continue;
    if (e.arena == graph::Poly::Global) {
      if (arena.global != nullptr) initStateEntry(e, arena.global + e.offset, 0);
    } else if (arena.voice != nullptr) {
      for (uint32_t g = 0; g < arena.voiceGroups; ++g)
        initStateEntry(e, arena.voice + static_cast<size_t>(g) * arena.voiceStride + e.offset, g);
    }
  }
}

}  // namespace pq::engine
