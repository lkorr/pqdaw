#include "pq/document/wire_depth.h"

#include <algorithm>
#include <cmath>

#include "pq/meta/registry.h"
#include "pq/meta/type.h"

namespace pq::doc {

namespace {
constexpr uint32_t kMaxFollow = 16;  // nested groups followed (kMaxGroupDepth)

SourceRange deviceOutput(const Project& p, DeviceId id, std::string_view port, uint32_t depth) {
  const Device* d = findDevice(p, id).device;
  if (d == nullptr || depth > kMaxFollow) return {};
  if (isValueDevice(*d)) {  // its curve's range (declared: linear 0 … 1)
    if (const dsp::Curve* c = d->curve(kValueParam)) {
      const double lo = std::min(c->min, c->max), hi = std::max(c->min, c->max);
      if (std::isfinite(lo) && std::isfinite(hi) && hi > lo) return {lo, hi};
      return {};
    }
    return {0.0, 1.0};
  }
  if (isGroupDevice(*d)) {
    if (port == kGroupInPort) return {};  // its In terminal: whatever reaches the group
    // Its main output is what reaches its Out terminal: followed when exactly one cable does.
    const Wire* only = nullptr;
    for (const Wire& w : wiresOf(p)) {
      if (w.toMixer() || w.toRecordInput() || w.to != id || w.param != kGroupOutPort) continue;
      if (only != nullptr) return {};
      only = &w;
    }
    if (only == nullptr || only->fromNoteSource() || only->fromMixerOut()) return {};
    return deviceOutput(p, only->from, only->port, depth + 1);
  }
  if (isMetaDevice(*d)) {
    const meta::Type* t = meta::findType(metaDeviceType(*d));
    if (t == nullptr || t->outputs.empty()) return {};
    const meta::OutputSpec* o = &t->outputs.front();
    for (const meta::OutputSpec& x : t->outputs)
      if (x.name == port) o = &x;
    return {o->lo, o->hi};
  }
  return {};
}
}  // namespace

SourceRange declaredRange(const Project& p, const Wire& w) {
  if (w.fromMixerOut()) return {};
  if (w.fromNoteSource()) {
    const NoteOutput* o = w.port.empty() ? nullptr : findNoteOutput(w.port);
    if (o == nullptr) return {};
    SourceRange r{0.0, 1.0};
    r.units = o->units;
    return r;
  }
  return deviceOutput(p, w.from, w.port, 0);
}

DepthMap depthMap(const SourceRange& r, bool bipolar) noexcept {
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

void defaultLaw(const Project& p, Wire& w) {
  w.law = WireLaw::Raw;
  w.amount = 1.0;
  w.bipolar = false;
  if (!knobTarget(p, w)) return;
  const SourceRange r = declaredRange(p, w);
  if (r.units) return;
  w.law = WireLaw::Depth;
  w.amount = kDefaultWireAmount;
  w.bipolar = r.bipolar();
}

}  // namespace pq::doc
