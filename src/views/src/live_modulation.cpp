#include "pq/views/live_modulation.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include "pq/document/devices.h"
#include "pq/document/racks.h"
#include "pq/views/devices/device_model.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/view_context.h"

namespace pq::views {

void LiveModulation::syncTargets() const {
  const uint64_t ends = ctx_.wireEnds();
  const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
  if (ends == endsOf_ && lib == libOf_) return;
  endsOf_ = ends;
  libOf_ = lib;
  ++targetsGen_;
  targets_.clear();
  byDevice_.clear();
  const doc::Snapshot& s = ctx_.doc();
  if (!s) return;
  // A macro's mapping (a Depth wire from a macro's value block) is the macro's knob, not modulation (as the rings).
  auto macroMapping = [&](const doc::Wire& w) {
    if (!w.depth() || w.fromNoteSource()) return false;
    const doc::Device* src = ctx_.findDevice(w.from).device;
    return src != nullptr && doc::isValueDevice(*src) && src->setting(doc::kMacroSetting) != nullptr;
  };
  // Sorted by (device, param): one target per control, whatever the number of cables into it.
  for (const doc::Wire& w : doc::wiresOf(*s)) {
    if (w.param.empty() || w.toMixer() || !w.to.valid()) continue;
    const doc::Device* to = ctx_.findDevice(w.to).device;
    if (!drivesControl(lib, to, w.param) || macroMapping(w)) continue;
    const dsp::Curve* curve = w.depth() && to != nullptr ? to->curve(w.param) : nullptr;
    // MX.5: 2 = Depth in a number curve's units (doc::depthInUnits)
    targets_.push_back({w.to, w.param, static_cast<uint8_t>(!w.depth() ? 1 : curve != nullptr && doc::depthInUnits(*curve) ? 2 : 0)});
  }
  std::sort(targets_.begin(), targets_.end(), [](const Target& a, const Target& b) {
    if (a.device != b.device) return a.device.value < b.device.value;
    if (const int c = a.param.compare(b.param); c != 0) return c < 0;
    return a.law > b.law;  // (the highest law first: unique keeps it)
  });
  targets_.erase(std::unique(targets_.begin(), targets_.end(),
                             [](const Target& a, const Target& b) { return a.device == b.device && a.param == b.param; }),
                 targets_.end());
  byDevice_.reserve(targets_.size());
  for (size_t i = 0; i < targets_.size(); ++i) byDevice_.push_back({targets_[i].device, static_cast<uint32_t>(i)});
}

const LiveModulation::Target* LiveModulation::find(doc::DeviceId device, std::string_view param, size_t* index) const {
  auto it = std::lower_bound(byDevice_.begin(), byDevice_.end(), device,
                             [](const auto& e, doc::DeviceId d) { return e.first.value < d.value; });
  for (; it != byDevice_.end() && it->first == device; ++it)
    if (targets_[it->second].param == param) {
      if (index != nullptr) *index = it->second;
      return &targets_[it->second];
    }
  return nullptr;
}

void LiveModulation::read(std::span<const uint32_t> own) {
  ModulationSource* src = ctx_.modulationSource();
  if (valuesFor_ != targetsGen_) {  // other cables: the new targets' (read below)
    valuesFor_ = targetsGen_;
    values_.assign(targets_.size(), ModSweep{});
    moved_.assign(targets_.size(), 0);
    shownAt_.assign(targets_.size(), -std::numeric_limits<double>::infinity());
    changedAt_.assign(targets_.size(), -std::numeric_limits<double>::infinity());
    askedAt_ = inViewAt_ = changedAt_;
    shown_.clear();
    query_.clear();
    lastRead_ = -1.0;
    allMoved_ = ++serial_;
  }
  if (src == nullptr || targets_.empty()) {
    if (lit_) {
      lit_ = false;
      std::fill(values_.begin(), values_.end(), ModSweep{});
      allMoved_ = ++serial_;
    }
    return;
  }
  const double t = MetaFace::clockNow();
  auto isShown = [&](uint32_t i) { return t - shownAt_[i] < kShownSeconds; };
  bool arrived = false;
  for (const uint32_t i : own) {
    arrived = arrived || !isShown(i);
    shownAt_[i] = t;
  }
  shownStale_ = shownStale_ || arrived;
  if (!arrived && lastRead_ >= 0.0 && t - lastRead_ < kFrameSeconds) return;  // this frame's read
  if (!src->modulationLive() && !lit_) return;  // idle: nothing to read
  lastRead_ = t;
  for (const uint32_t i : shown_) shownStale_ = shownStale_ || !isShown(i);
  if (shownStale_) {
    shownStale_ = false;
    shown_.clear();
    query_.clear();
    for (uint32_t i = 0; i < targets_.size(); ++i) {
      if (isShown(i)) {
        shown_.push_back(i);
        query_.push_back({targets_[i].device, targets_[i].param});
      } else {
        values_[i] = ModSweep{};  // gone from the screen: read again when it is back
      }
    }
  }
  if (shown_.empty()) {  // (a host whose cables are all macro mappings)
    lit_ = false;
    return;
  }
  ++reads_;
  fresh_.assign(query_.size(), ModSweep{});
  src->readModulationNow(query_, fresh_);
  bool changed = false, lit = false;
  for (size_t k = 0; k < fresh_.size(); ++k) {
    const uint32_t i = shown_[k];
    lit = lit || (fresh_[k].known && fresh_[k].now != 0.0f);
    if (fresh_[k].known == values_[i].known && fresh_[k].now == values_[i].now) continue;
    if (!changed) ++serial_;
    changed = true;
    moved_[i] = serial_;
    changedAt_[i] = t;
    values_[i] = fresh_[k];
  }
  lit_ = lit;
}

bool LiveModulation::live() const {
  const ModulationSource* src = ctx_.modulationSource();
  return src != nullptr && (lit_ || src->modulationLive()) && !targets_.empty();
}

bool LiveModulation::moves(doc::DeviceId device, std::string_view param) {
  size_t i = 0;
  if (valuesFor_ != targetsGen_ || find(device, param, &i) == nullptr) return false;
  const double t = MetaFace::clockNow();
  if (t - shownAt_[i] >= kShownSeconds) return false;
  if (t - askedAt_[i] >= kShownSeconds) inViewAt_[i] = t;
  askedAt_[i] = t;
  return t - std::max(changedAt_[i], inViewAt_[i]) < kStillSeconds;
}

bool LiveModulation::modulated(doc::DeviceId device, std::string_view param) const {
  syncTargets();
  return find(device, param) != nullptr;
}

std::optional<LiveModulation::Now> LiveModulation::now(doc::DeviceId device, std::string_view param) const {
  syncTargets();
  size_t i = 0;
  const Target* t = find(device, param, &i);
  if (t == nullptr || valuesFor_ != targetsGen_ || i >= values_.size() || !values_[i].known || values_[i].now == 0.0f) return std::nullopt;
  return Now{values_[i].now, t->law};
}

std::optional<double> LiveModulation::ghostPosition(doc::DeviceId device, std::string_view param, double pos,
                                                    const dsp::Curve& curve, const devices::ParamInfo* info) const {
  const std::optional<Now> n = now(device, param);
  if (!n) return std::nullopt;
  const double d = static_cast<double>(n->delta);
  double g = pos;
  // The tap's domain (lower.h "Modulation wires"; DeviceChainView's rings convert the same way).
  (void)info;
  if ((n->law == 1 && doc::addsInUnits(curve)) || n->law == 2) {  // Raw on a linear curve, MX.5 Depth on a number curve: units
    g = dsp::curvePosition(curve, dsp::curveOutput(curve, dsp::evalCurveUnits(curve, pos) + d), pos);
  } else {  // the knob's position
    g = pos + d;
  }
  if (!std::isfinite(g)) return std::nullopt;
  g = std::clamp(g, 0.0, 1.0);
  if (std::fabs(g - pos) < 1e-5) return std::nullopt;
  return g;
}

}  // namespace pq::views
