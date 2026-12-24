// VS.46: which atoms are linear in a sound (pq/graph/linear_rule.h).
#include "pq/graph/linear_rule.h"

#include <algorithm>
#include <optional>
#include <string_view>
#include <vector>

namespace pq::graph {

namespace {

struct Entry {
  std::string_view atom;
  std::string_view sums;  // the inputs' names
  std::string_view product = {};
  bool response = false;
};

constexpr Entry kLinear[] = {
    {"add", "a b"},
    {"sub", "a b"},
    {"neg", "x"},
    {"mul", "", "a b"},
    {"div", "a"},
    {"muladd", "c", "a b"},
    {"lerp", "a b"},
    {"select", "a b"},
    {"mux", "in"},
    {"demux", "x"},
    {"channel", "x"},
    {"pack", "in"},
    {"voice_sum", "x"},
    {"gain", "x"},
    {"gain_add", "acc x"},
    {"svf", "x"},
    {"crossover", "x xr"},
    {"widen", "x xr"},  // (its delay, through all-passes, is one of 8 ms)
    {"z1", "x"},
    {"lead", "x"},
    {"latency", "x"},  // (the other ways are held back as long: nothing is late by it)
    {"oversample_up", "x"},
    {"oversample_down", "x"},
    {"convolve", "x right", "", true},
};

uint32_t bitsOf(const AtomSignature& s, std::string_view names) noexcept {
  uint32_t bits = 0;
  while (!names.empty()) {
    const std::string_view name = names.substr(0, names.find(' '));
    for (size_t i = 0; i < s.inputs.size(); ++i)
      if (s.inputs[i].name == name) bits |= 1u << i;
    names.remove_prefix(std::min(name.size() + 1, names.size()));
  }
  return bits;
}

}  // namespace

bool LinearRule::takes(const AtomSignature& s, uint32_t input) const noexcept {
  return !s.inputs.empty() && ((sums | product) >> specIndex(s, input) & 1u) != 0;
}

const LinearRule* linearRule(AtomId atom) noexcept {
  static const std::vector<LinearRule> rules = [] {  // by atom id; no input: none
    const AtomRegistry& all = AtomRegistry::builtin();
    std::vector<LinearRule> of(all.size());
    for (const Entry& e : kLinear)
      if (const std::optional<AtomId> id = all.find(e.atom)) of[*id] = LinearRule{bitsOf(all.get(*id), e.sums), bitsOf(all.get(*id), e.product), e.response};
    return of;
  }();
  return atom < rules.size() && (rules[atom].sums | rules[atom].product) != 0 ? &rules[atom] : nullptr;
}

SoundPath soundPath(const Patch& p, NodeIndex in, NodeIndex out) {
  // (Over all wires again and again: the engines this is asked of have some ten nodes.)
  std::vector<uint8_t> heard(p.nodeCount(), 0);  // by `out`
  heard[out] = 1;
  for (bool more = true; more;) {
    more = false;
    for (const Wire& w : p.wires())
      if (heard[w.to.node] != 0 && heard[w.from.node] == 0) heard[w.from.node] = 1, more = true;
  }
  SoundPath path;
  if (heard[in] == 0) return path;
  enum : uint8_t { kNew, kOpen, kDone };
  std::vector<uint8_t> sound(p.nodeCount(), kNew);
  std::vector<uint32_t> factors(p.nodeCount(), 0);
  const auto follow = [&](auto&& self, NodeIndex at) -> bool {
    sound[at] = kOpen;
    for (const Wire& w : p.wires()) {
      const NodeIndex to = w.to.node;
      if (w.from.node != at || heard[to] == 0 || to == out) continue;
      const LinearRule* r = p.node(to).kind == NodeKind::Atom ? linearRule(p.node(to).atom) : nullptr;
      if (r == nullptr || !r->takes(atomSignature(p.node(to).atom), w.to.port)) return false;
      if (w.to.port < 32) factors[to] |= r->product & 1u << w.to.port;
      if (factors[to] != 0 && factors[to] == r->product) return false;  // (the sound times itself)
      path.response = path.response || r->response;
      if (sound[to] == kOpen || (sound[to] == kNew && !self(self, to))) return false;  // (round and round)
    }
    sound[at] = kDone;
    return true;
  };
  if (!follow(follow, in)) return path;
  path.linear = true;
  for (NodeIndex i = 0; i < p.nodeCount(); ++i) {
    if (heard[i] == 0 || sound[i] != kNew || i == out) continue;
    const Node& d = p.node(i);
    const AtomSignature* s = d.kind == NodeKind::Atom ? &atomSignature(d.atom) : nullptr;
    const bool moves = s != nullptr ? s->category == AtomCategory::Generator || s->category == AtomCategory::Sample || s->category == AtomCategory::Io || s->has(atom_flags::kNeedsTransport)
                                    : d.kind != NodeKind::Const && d.kind != NodeKind::Param && d.kind != NodeKind::Input;
    path.linear = path.linear && !moves;
  }
  return path;
}

}  // namespace pq::graph
