// T6.2: reported latency of a typed patch (pq/graph/latency.h) and the atoms' latency rules (latency_rules.h).
#include "pq/graph/latency.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "latency_rules.h"
#include "pq/dsp/oversample.h"
#include "pq/dsp/wave_live.h"

namespace pq::graph {

namespace latency_rules {

double frames(const LatencyArgs& a) noexcept {
  if (a.numInputs < 2 || a.known[1] == 0 || !(a.value[1] >= 0.5)) return 0.0;  // below half a sample: a wire
  return a.value[1] / static_cast<double>(std::max(a.factor, 1u));
}

double converter(const LatencyArgs& a) noexcept {
  if (a.numInputs < 2 || a.known[1] == 0) return 0.0;
  return 0.5 * dsp::os::roundTripLatency(dsp::os::sanitizeFactor(static_cast<float>(a.value[1])));
}

double waveLive(const LatencyArgs& a) noexcept {
  constexpr uint32_t kMode = 9, kCorr = 10;
  if (a.numInputs <= kCorr || a.known[kCorr] == 0 || a.value[kCorr] == 0.0) return 0.0;
  const uint32_t n = std::max(a.factor, 1u);
  const bool automatic = a.known[kMode] != 0 && a.value[kMode] != std::floor(a.value[kMode]);
  return static_cast<double>(dsp::liveCorrDelay(n, automatic)) / static_cast<double>(n);
}

}  // namespace latency_rules

double latencyFrames(double frames, double timeSeconds, double rate) noexcept {
  if (!(timeSeconds > 0.0) || !(rate > 0.0)) return frames;
  return frames + std::round(timeSeconds * rate);
}

namespace {

// What node v itself reports (its atom's rule; the inputs that are literals).
double reported(const TypedPatch& typed, const Adjacency& adj, NodeIndex v) {
  const Patch& p = typed.patch;
  const Node& nd = p.node(v);
  if (nd.kind != NodeKind::Atom) return 0.0;
  const AtomSignature& sig = atomSignature(nd.atom);
  if (sig.latency == nullptr) return 0.0;
  std::vector<double> value(nd.numInputs, 0.0);
  std::vector<uint8_t> known(nd.numInputs, 0);
  for (uint32_t i = 0; i < nd.numInputs; ++i) {
    const WireIndex w = adj.driver[p.flatInput(v, i)];
    if (w == kNone) continue;
    const NodeIndex d = p.wire(w).from.node;
    if (p.node(d).kind != NodeKind::Const) continue;
    value[i] = p.constant(d).value();
    known[i] = 1;
  }
  LatencyArgs a;
  a.numInputs = nd.numInputs;
  a.value = value.data();
  a.known = known.data();
  a.factor = v < typed.origin.size() ? typed.factorOf(typed.origin[v].region) : 1u;
  return std::max(0.0, sig.latency(a));
}

bool driving(const Patch& p, const Adjacency& adj, WireIndex w) {
  const Wire& wr = p.wire(w);
  return adj.driver[p.flatInput(wr.to.node, wr.to.port)] == w;  // the input's driver (first wins)
}

// The strongly connected components (iterative Tarjan over the driver wires), sinks first: in reverse every component's
// drivers outside it are known, forward everything outside it that it drives.
struct Components {
  std::vector<NodeIndex> members;
  std::vector<uint32_t> end;  // members[end[k-1] .. end[k]) is component k
  std::vector<uint32_t> of;   // per node
  std::span<const NodeIndex> at(size_t k) const { return std::span(members).subspan(k == 0 ? 0u : end[k - 1], end[k] - (k == 0 ? 0u : end[k - 1])); }
};

Components components(const Patch& p, const Adjacency& adj) {
  const uint32_t n = p.nodeCount();
  Components out;
  constexpr uint32_t kUnseen = 0xFFFFFFFFu;
  std::vector<uint32_t> idx(n, kUnseen), low(n, 0);
  std::vector<uint8_t> onStack(n, 0);
  std::vector<NodeIndex> stack;
  struct Frame {
    NodeIndex v;
    uint32_t edge;
  };
  std::vector<Frame> call;
  out.members.reserve(n);
  uint32_t counter = 0;
  for (NodeIndex root = 0; root < n; ++root) {
    if (idx[root] != kUnseen) continue;
    idx[root] = low[root] = counter++;
    stack.push_back(root);
    onStack[root] = 1;
    call.push_back({root, 0});
    while (!call.empty()) {
      const NodeIndex v = call.back().v;
      const auto wires = adj.outgoing(v);
      if (call.back().edge < wires.size()) {
        const WireIndex w = wires[call.back().edge++];
        if (!driving(p, adj, w)) continue;
        const NodeIndex t = p.wire(w).to.node;
        if (idx[t] == kUnseen) {
          idx[t] = low[t] = counter++;
          stack.push_back(t);
          onStack[t] = 1;
          call.push_back({t, 0});
        } else if (onStack[t]) {
          low[v] = std::min(low[v], idx[t]);
        }
        continue;
      }
      call.pop_back();
      if (!call.empty()) low[call.back().v] = std::min(low[call.back().v], low[v]);
      if (low[v] != idx[v]) continue;
      NodeIndex m = kNone;
      do {
        m = stack.back();
        stack.pop_back();
        onStack[m] = 0;
        out.members.push_back(m);
      } while (m != v);
      out.end.push_back(static_cast<uint32_t>(out.members.size()));
    }
  }
  out.of.assign(n, 0);
  for (uint32_t k = 0; k < out.end.size(); ++k)
    for (const NodeIndex m : out.at(k)) out.of[m] = k;
  return out;
}

}  // namespace

std::vector<double> pathLatency(const TypedPatch& typed) {
  const Patch& p = typed.patch;
  std::vector<double> lat(p.nodeCount(), 0.0);
  if (lat.empty()) return lat;
  const Adjacency adj = p.adjacency();
  const Components comps = components(p, adj);
  // The latest of v's drivers outside its component.
  const auto arriving = [&](NodeIndex v) {
    double in = 0.0;
    for (uint32_t i = 0; i < p.node(v).numInputs; ++i)
      if (const WireIndex w = adj.driver[p.flatInput(v, i)]; w != kNone)
        if (const NodeIndex d = p.wire(w).from.node; comps.of[d] != comps.of[v]) in = std::max(in, lat[d]);
    return in;
  };
  for (size_t k = comps.end.size(); k-- > 0;) {
    // A cycle: every member is reachable from every entry, and going round adds nothing. (Off any cycle: one member; a
    // self-loop's own value counts as 0.)
    double entry = 0.0;
    for (const NodeIndex m : comps.at(k)) entry = std::max(entry, arriving(m));
    for (const NodeIndex m : comps.at(k)) lat[m] = entry + reported(typed, adj, m);
  }
  return lat;
}

std::vector<double> soundPlace(const TypedPatch& typed, std::span<const double> latency, std::span<const NodeIndex> outs) {
  const Patch& p = typed.patch;
  std::vector<double> place(p.nodeCount(), std::numeric_limits<double>::infinity());
  if (place.empty()) return place;
  const Adjacency adj = p.adjacency();
  const Components comps = components(p, adj);
  for (const NodeIndex o : outs) place[o] = latency[o];
  for (size_t k = 0; k < comps.end.size(); ++k) {
    double in = std::numeric_limits<double>::infinity();
    for (const NodeIndex m : comps.at(k)) {
      double after = place[m];
      for (const WireIndex w : adj.outgoing(m))
        if (const NodeIndex t = p.wire(w).to.node; comps.of[t] != k && driving(p, adj, w)) after = std::min(after, place[t]);
      if (std::isfinite(after)) in = std::min(in, after - reported(typed, adj, m));
    }
    for (const NodeIndex m : comps.at(k)) place[m] = in;
  }
  return place;
}

double arrivalLatency(const TypedPatch& typed, std::span<const double> latency, NodeIndex node) {
  const Patch& p = typed.patch;
  if (node >= p.nodeCount() || node >= latency.size()) return 0.0;
  return latency[node];  // an out / export has no latency of its own: what arrives is its driver's
}

}  // namespace pq::graph
