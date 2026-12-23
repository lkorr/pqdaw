// The Wavetable meta module (TMM.5): pq/meta/wavetable.h.
#include "pq/meta/wavetable.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <complex>
#include <string_view>

#include "pq/dsp/tables.h"
#include "pq/dsp/wave_live.h"
#include "pq/meta/table_builder.h"

namespace pq::meta {

namespace {

constexpr std::array<InputSpec, 2> kInputs = {{
    // TMM.10-fix1: x unwired is phase 0; at the note source the chain gives it the note's phase (Reads::Phase).
    {"x", "Phase in", InputDefault::Zero, graph::Kind::Real, Reads::Phase},
    {"pos", "Position in", InputDefault::Zero},
}};
constexpr std::array<ParamSpec, 8> kParams = {{
    {"phase", "Phase", 0.0, 0.0, 1.0, graph::Unit::None, dsp::CurvePreset::Linear, 0.0, true, false},
    {"position", "Position", 0.0, 0.0, 1.0, graph::Unit::None, dsp::CurvePreset::Linear, 0.0, false, false},
    // bug-wavetable: 3× the folds (wave_warp.h kFoldMaxTheta = 12π) on an exponential knob: half the travel is the old
    // full range (fold ⅓), fine at the low end as before.
    {"fold", "Fold", 0.0, 0.0, 1.0, graph::Unit::None, dsp::CurvePreset::Exponential, kWtFoldCurveK, false, true},
    {"warp", "Warp", 0.0, -1.0, 1.0, graph::Unit::None, dsp::CurvePreset::Linear, 0.0, false, true},
    {"sync", "Sync", 0.0, 0.0, 1.0, graph::Unit::None, dsp::CurvePreset::Linear, 0.0, false, true},
    // WT.3: the shaping section (wave_warp.h pdPhase / shapeValue).
    {"pd", "Phase distortion", 0.0, -1.0, 1.0, graph::Unit::None, dsp::CurvePreset::Linear, 0.0, false, true},
    {"drive", "Drive", 0.0, 0.0, 1.0, graph::Unit::None, dsp::CurvePreset::Linear, 0.0, false, true},
    {"bias", "Bias", 0.0, -1.0, 1.0, graph::Unit::None, dsp::CurvePreset::Linear, 0.0, false, true},
}};
constexpr std::array<SettingSpec, 3> kSettings = {{
    {"mode", "Mode", 0.0, 0.0, 1.0, 2},
    {"warpMode", "Warp mode", 0.0, 0.0, 2.0, 3},
    {"os", "Oversampling", 0.0, 0.0, 4.0, 5},  // TMM.8: 0 auto, 1 … 4 = ×2 / ×4 / ×8 / ×16
}};
constexpr std::array<OutputSpec, 1> kOutputs = {{{"out", graph::kWidthInfer}}};  // BR.K: per channel of `x`, `pos`

// Body node ids (stable: the reading atom's state key is the call path plus its id).
enum : uint32_t {
  kAddPhase, kFrac, kAddPos, kLo, kHi, kClip, kRead, kLive, kZero, kModeK, kCorrK, kShape, kAddX,
  // TX.mod-all: Shape mode's live path (u = frac(clip((x + 1)/2, 0, 1)) inside the region, then wavetable_live).
  kShapeOneK, kShapeHalfK, kShapeAdd1, kShapeHalf, kShapeClip, kShapeFrac,
  kSweepHalfK, kSweepHalfK2, kSweepAxis, kSweepClip  // AQ.11
};


// Which controls the live path applies (wavetable.h kWtLive*): the phase stages run sync → warp → pd, so a live stage
// takes the ones before it along (a baked one would be applied after it); the value stage (bias, fold, drive) is one
// composition, live or baked as a whole (WT.3).
struct LiveSet {
  bool warp = false, sync = false, pd = false;
  bool value = false;  // fold, drive and bias
  bool any() const noexcept { return warp || sync || pd || value; }
};
LiveSet liveSet(std::span<const uint8_t> modulated) {
  auto mod = [&](uint32_t i) { return i < modulated.size() && modulated[i] != 0; };
  LiveSet s;
  s.pd = mod(kWtPd);
  s.warp = mod(kWtWarp) || s.pd;
  s.sync = mod(kWtSync) || s.warp;
  s.value = mod(kWtFold) || mod(kWtDrive) || mod(kWtBias);
  return s;
}

// AQ.11 (wavetable.h "Swept"): Type::sweep.
void sweepHook(std::span<const double> settings, std::span<const double> values, std::span<const uint8_t> wired,
               std::span<uint8_t> modulated) {
  auto setting = [&](uint32_t i) { return i < settings.size() && std::isfinite(settings[i]) ? settings[i] : 0.0; };
  if (setting(kWtMode) >= 0.5 || std::round(setting(kWtOversampling)) >= 1.0) return;  // Shape mode; a chosen factor
  if (kWtInPos < wired.size() && wired[kWtInPos] != 0) return;
  for (const uint32_t i : {kWtPosition, kWtWarp, kWtSync, kWtPd})
    if (i < modulated.size() && modulated[i] != kParamStatic) return;
  int32_t one = -1;
  for (const uint32_t i : {kWtFold, kWtDrive, kWtBias}) {
    if (i >= modulated.size()) return;
    if (modulated[i] == kParamStatic) {
      if (i >= values.size() || values[i] != 0.0) return;
    } else {
      if (one >= 0 || modulated[i] != kParamControl) return;
      one = static_cast<int32_t>(i);
    }
  }
  if (one >= 0) modulated[static_cast<size_t>(one)] = kParamSwept;
}

}  // namespace

int32_t wavetableSwept(std::span<const uint8_t> modulated) noexcept {
  for (const uint32_t i : {kWtFold, kWtDrive, kWtBias})
    if (i < modulated.size() && modulated[i] == kParamSwept) return static_cast<int32_t>(i);
  return -1;
}

uint8_t wavetableLiveControls(std::span<const double> /*settings*/, std::span<const uint8_t> modulated) noexcept {
  // TX.mod-all: Shape mode applies them live too (its curve is read through the same live path once one is modulated).
  const LiveSet l = liveSet(modulated);
  return static_cast<uint8_t>((l.value ? kWtLiveFold | kWtLiveDrive | kWtLiveBias : 0) | (l.warp ? kWtLiveWarp : 0) |
                              (l.sync ? kWtLiveSync : 0) | (l.pd ? kWtLivePd : 0));
}

uint32_t wavetableOversampling(std::span<const double> settings, std::span<const uint8_t> modulated) noexcept {
  const double v = kWtOversampling < settings.size() && std::isfinite(settings[kWtOversampling]) ? settings[kWtOversampling] : 0.0;
  const auto choice = static_cast<uint32_t>(std::clamp(std::round(v), 0.0, 4.0));
  if (choice > 0) return 1u << choice;
  const bool shape = kWtMode < settings.size() && settings[kWtMode] >= 0.5;
  const LiveSet live = liveSet(modulated);
  if (shape && !live.any()) return 2;
  // TMM.8-fix (measured, QUESTIONS TMM.8): ×16 whenever the read phase moves (a live warp or sync: their kinks and
  // steps at 4.4 kHz alias −89 … −94 dBFS at ×8 with an envelope at full depth, −105 at ×16); ×8 for fold alone.
  // TX.mod-all: Shape mode with a live control reads through the same live path, by the same rule. WT.3: a live pd
  // takes sync along (×16); the value stage alone ×8, as fold. WV.1: the factor is what the worst note needs, not what a
  // note costs (body: liveRead).
  return live.sync ? 16u : 8u;
}

namespace {

Status body(Builder& b) {
  const bool shape = b.setting(kWtMode) >= 0.5;
  const std::span<const uint8_t> modulated = b.context().modulated;
  std::vector<double> settings(kSettings.size());
  for (size_t i = 0; i < settings.size(); ++i) settings[i] = b.setting(i);
  const uint32_t os = wavetableOversampling(settings, modulated);
  // OS.1: an automatic factor (os = auto) is capped inside a feedback loop by the project's loop oversampling.
  const bool autoOs = !(kWtOversampling < settings.size() && std::isfinite(settings[kWtOversampling]) &&
                        std::round(settings[kWtOversampling]) >= 1.0);
  const auto lo = b.konst(0.0, kLo), hi = b.konst(1.0, kHi);
  auto readPhase = [&] { return b.atom("frac", {b.atom("add", {b.input(kWtInX), b.param(kWtPhase)}, kAddPhase)}, kFrac); };
  if (const int32_t swept = wavetableSwept(modulated); swept >= 0) {  // AQ.11 (Phase mode, a static position: sweepHook)
    const auto ph = readPhase();
    auto at = b.param(static_cast<size_t>(swept));
    if (swept == static_cast<int32_t>(kWtBias))
      at = b.atom("muladd", {at, b.konst(0.5, kSweepHalfK), b.konst(0.5, kSweepHalfK2)}, kSweepAxis);
    b.output(0, b.atom("wavetable_pos", {ph, b.atom("clip", {at, lo, hi}, kSweepClip), b.slot(0)}, kRead));
    return Ok{};
  }
  const auto pos = b.atom("clip", {b.atom("add", {b.param(kWtPosition), b.input(kWtInPos)}, kAddPos), lo, hi}, kClip);
  // TX.mod-all ("a wire into a param makes it live at audio rate": one rule, pq/document/lower.h "Modulation wires"):
  // every modulated fold / warp / sync is applied per sample, in Phase and in Shape mode; the unmodulated ones stay
  // baked into the table.
  const LiveSet live = liveSet(modulated);
  // The live read of phase `ph`: the live controls wired, 0 for the others (baked into the table). WV.1: in Phase mode
  // at an automatic factor the kernel may compute fewer of the region's frames for a note that needs no more
  // (pq/dsp/wave_live.h "Stride"); a factor the user set runs every frame.
  auto liveRead = [&](Builder::PortRef ph) {
    const auto zero = b.konst(0.0, kZero);
    const double wm = (live.warp ? b.setting(kWtWarpMode) : 0.0) + (autoOs && !shape ? double{dsp::kLiveAutomatic} : 0.0);
    return b.atom("wavetable_live",
                  {ph, pos, live.warp ? b.param(kWtWarp) : zero, live.value ? b.param(kWtFold) : zero,
                   live.sync ? b.param(kWtSync) : zero, live.pd ? b.param(kWtPd) : zero,
                   live.value ? b.param(kWtDrive) : zero, live.value ? b.param(kWtBias) : zero, b.slot(0),
                   b.konst(wm, kModeK), b.konst(live.warp || live.sync ? 1.0 : 0.0, kCorrK)},
                  kLive);
  };
  if (shape) {
    // Shape mode: x (plus the phase slider as a bias) through the table as a curve, ADAA, in its own region.
    const auto x = b.atom("add", {b.input(kWtInX), b.param(kWtPhase)}, kAddX);
    const uint16_t region = b.region(os, {}, autoOs);
    if (!live.any()) {
      const auto y = b.atom("wavetable_shape", {x, pos, b.slot(0)}, kShape);
      b.inRegion(y, region);
      b.output(0, y);
      return Ok{};
    }
    // With a live control the curve is read through the live path: its read phase u = clip((x + 1)/2, 0, 1) is formed
    // inside the region (x is up-converted as a signal, so a fast input never looks like a phase wrap), and the live
    // read's band follows |Δu| as Phase mode's follows |Δφ| (the curve's k-th harmonic sits at k·|du/dt|); frac maps
    // the clamp's top u = 1 to T(0) = T(1), as wavetable_shape's curve does. Not ADAA: the clamp's corner (|x| > 1) is
    // not corrected (first-order ADAA only attenuated it).
    const auto a1 = b.atom("add", {x, b.konst(1.0, kShapeOneK)}, kShapeAdd1);
    const auto half = b.atom("mul", {a1, b.konst(0.5, kShapeHalfK)}, kShapeHalf);
    const auto cu = b.atom("clip", {half, lo, hi}, kShapeClip);
    const auto u = b.atom("frac", {cu}, kShapeFrac);
    const auto y = liveRead(u);
    for (const auto n : {a1, half, cu, u, y}) b.inRegion(n, region);
    b.output(0, y);
    return Ok{};
  }
  const auto ph = readPhase();
  if (!live.any()) {
    b.output(0, b.atom("wavetable_pos", {ph, pos, b.slot(0)}, kRead));
    return Ok{};
  }
  // The live path: an oversample region around one wavetable_live read; the phase enters by interpolation.
  b.bind(ph, "ph");
  const auto y = liveRead(ph);
  b.inRegion(y, b.region(os, {"ph"}, autoOs));
  b.output(0, y);
  return Ok{};
}

// TMM.8-fix: the table depends on which controls the live path applies and on Shape mode (Type::tableVariant).
// TX.mod-all: Shape mode with a live control reads the live path's table (the same variant as Phase mode's).
uint32_t tableVariant(std::span<const double> settings, std::span<const uint8_t> modulated) {
  const LiveSet l = liveSet(modulated);
  if (kWtMode < settings.size() && settings[kWtMode] >= 0.5 && !l.any()) return 8u;
  const int32_t swept = wavetableSwept(modulated);  // AQ.11: a slot of its own per swept control
  return (l.warp ? 1u : 0u) | (l.value ? 2u : 0u) | (l.sync ? 4u : 0u) | (l.pd ? 16u : 0u) |
         (swept >= 0 ? static_cast<uint32_t>(swept) << 5 : 0u);
}

std::vector<ResourceRequest> resources(std::span<const double>, std::span<const uint8_t> modulated) {
  std::vector<ResourceRequest> r = {ResourceRequest{ResourceKind::FrameTable, 0}};
  if (wavetableSwept(modulated) >= 0) r.push_back(ResourceRequest{ResourceKind::FrameTable, 1});  // AQ.11: the face's
  return r;
}

uint64_t mix(uint64_t h, uint64_t v) noexcept {
  for (int i = 0; i < 8; ++i, v >>= 8) h = (h ^ (v & 0xFF)) * 1099511628211ull;
  return h;
}

constexpr std::string_view kSpectral = "spectral", kCrossfade = "crossfade";

// The keyframes / gaps / flags of a valid data value, without copying the cycles.
struct DataRefs {
  std::vector<const DataValue*> keys;  // records {pos, cycle}
  const DataValue* gaps = nullptr;
  uint32_t frames = kWtDefaultFrames;
  bool removeDc = false, normalise = false;
  const DataValue* name = nullptr;  // WT.7: the table's name (a string; absent: none)
};

std::string readRefs(const DataValue& v, DataRefs& out) {
  if (v.kind != DataValue::Kind::Record) return "wavetable data must be a record";
  for (const auto& [name, _] : v.fields)
    if (name != "keyframes" && name != "gaps" && name != "frames" && name != "removeDc" && name != "normalise" &&
        name != "name")
      return "wavetable data has an unknown field '" + name + "'";
  const DataValue* keys = v.field("keyframes");
  if (keys == nullptr || keys->kind != DataValue::Kind::List) return "wavetable data needs a 'keyframes' list";
  if (keys->items.empty() || keys->items.size() > dsp::kMaxKeyframes) return "a wavetable has 1 to 256 keyframes";
  out.keys.clear();
  double prev = 0.0;
  for (size_t i = 0; i < keys->items.size(); ++i) {
    const DataValue& k = keys->items[i];
    const std::string at = "keyframe " + std::to_string(i);
    const DataValue* nodes = k.kind == DataValue::Kind::Record ? k.field("nodes") : nullptr;
    if (k.kind != DataValue::Kind::Record || k.fields.size() != (nodes != nullptr ? 3u : 2u))
      return at + " must be {pos, cycle[, nodes]}";
    const DataValue* pos = k.field("pos");
    const DataValue* cyc = k.field("cycle");
    if (pos == nullptr || pos->kind != DataValue::Kind::Number || cyc == nullptr || cyc->kind != DataValue::Kind::Floats)
      return at + " must be {pos: number, cycle: floats}";
    if (nodes != nullptr && (nodes->kind != DataValue::Kind::Floats || !wavetableNodeCurve(nodes->floats)))
      return at + ": nodes must be a node curve (pq/meta/wavetable.h wavetableNodeData)";
    if (!(pos->number >= 0.0 && pos->number <= 1.0)) return at + ": pos must be in [0, 1]";
    if (pos->number < prev) return at + ": keyframe positions must not decrease";
    prev = pos->number;
    if (cyc->floats.size() != dsp::kKeyframeCycle) return at + ": a cycle has 2048 samples";
    out.keys.push_back(&k);
  }
  out.gaps = v.field("gaps");
  if (out.gaps != nullptr) {
    if (out.gaps->kind != DataValue::Kind::List || out.gaps->items.size() != keys->items.size() - 1)
      return "'gaps' must list one mode per gap between keyframes";
    for (const DataValue& g : out.gaps->items)
      if (g.kind != DataValue::Kind::String || (g.text != kSpectral && g.text != kCrossfade))
        return "a gap is \"spectral\" or \"crossfade\"";
  }
  auto flag = [&](const char* name, bool& to) -> std::string {
    const DataValue* f = v.field(name);
    if (f == nullptr) return {};
    if (f->kind != DataValue::Kind::Number || (f->number != 0.0 && f->number != 1.0))
      return std::string("'") + name + "' is 0 or 1";
    to = f->number != 0.0;
    return {};
  };
  out.name = v.field("name");  // WT.7
  if (out.name != nullptr && out.name->kind != DataValue::Kind::String) return "'name' is a string";
  if (std::string e = flag("removeDc", out.removeDc); !e.empty()) return e;
  if (std::string e = flag("normalise", out.normalise); !e.empty()) return e;
  if (const DataValue* f = v.field("frames")) {
    if (f->kind != DataValue::Kind::Number || !(f->number >= 1.0 && f->number <= dsp::kMaxKeyframes) ||
        f->number != std::floor(f->number))
      return "'frames' is a whole number from 1 to 256";
    out.frames = static_cast<uint32_t>(f->number);
  }
  return {};
}

std::string dataProblemHook(const DataValue& v) { return wavetableDataProblem(v); }

Status frameTable(const TableSource& src, uint32_t index, TableJob& out) {
  // AQ.11: swept, table 0 is the sweep and table 1 the one the face draws; else there is one.
  const int32_t sweptParam = wavetableSwept(src.modulated);
  if (index > (sweptParam >= 0 ? 1u : 0u)) return Error{ErrorCode::InvalidArgument, "the Wavetable has no such table", {}};
  DataPtr data = src.data ? src.data : wavetableDefaultData();
  DataRefs refs;
  if (std::string e = readRefs(*data, refs); !e.empty()) return Error{ErrorCode::InvalidArgument, std::move(e), {}};
  out.data = data;
  out.keys.clear();
  out.gaps.clear();
  out.exact.clear();
  out.exact.reserve(refs.keys.size());
  for (const DataValue* k : refs.keys) {
    out.keys.push_back(dsp::Keyframe{static_cast<float>(k->field("pos")->number), k->field("cycle")->floats});
    // WS.1: a node-drawn keyframe whose segments are polynomials is an exact curve in Shape mode (the builder checks
    // it against the cycle; basic shapes it finds itself).
    if (const DataValue* nodes = k->field("nodes"); nodes != nullptr && nodes->kind == DataValue::Kind::Floats)
      if (const std::optional<dsp::Curve> c = wavetableNodeCurve(nodes->floats))
        if (const std::optional<dsp::ExactCycle> e = dsp::curveExact(*c)) {
          out.exact.push_back(*e);
          out.keys.back().exact = &out.exact.back();
        }
  }
  if (refs.gaps != nullptr)
    for (const DataValue& g : refs.gaps->items)
      out.gaps.push_back(g.text == kCrossfade ? dsp::GapMode::Crossfade : dsp::GapMode::Spectral);
  auto param = [&](uint32_t i) {
    const ParamSpec& p = kParams[i];
    const double v = i < src.params.size() && std::isfinite(src.params[i]) ? src.params[i] : p.def;
    return static_cast<float>(std::clamp(v, p.min, p.max));
  };
  dsp::FrameTableSpec& s = out.spec;
  s = dsp::FrameTableSpec{};
  // One keyframe: every dense frame would be the same, so build one (the readers' single-frame path).
  s.denseFrames = out.keys.size() == 1 ? 1u : refs.frames;
  // TMM.8: Phase mode bakes only the controls its live path does not apply; Shape mode bakes all three into the curve
  // and builds the antiderivative arrays its ADAA reads. TX.mod-all: Shape mode with a live control reads through the
  // live path, so its table is the live path's (the unmodulated controls baked, no antiderivative).
  const bool shape = kWtMode < src.settings.size() && src.settings[kWtMode] >= 0.5;
  const LiveSet live = liveSet(src.modulated);
  const bool adaa = shape && !live.any();
  s.bake.fold = live.value ? 0.0f : param(kWtFold);
  s.bake.warp = live.warp ? 0.0f : param(kWtWarp);
  s.bake.sync = live.sync ? 0.0f : param(kWtSync);
  s.bake.pd = live.pd ? 0.0f : param(kWtPd);  // WT.3
  s.bake.drive = live.value ? 0.0f : param(kWtDrive);
  s.bake.bias = live.value ? 0.0f : param(kWtBias);  // WT.6: the bias acts alone too
  s.antiderivative = adaa;  // (WT.5: every bake is full-band, so the table is pitch-independent and Print is exact)
  const double wm = kWtWarpMode < src.settings.size() ? src.settings[kWtWarpMode] : kSettings[kWtWarpMode].def;
  const auto mode = static_cast<uint32_t>(std::clamp(std::isfinite(wm) ? std::round(wm) : 0.0, 0.0, 2.0));
  // The warp mode matters only with a warp: an unwarped table is the same in every mode (shared).
  s.bake.warpMode = s.bake.warp != 0.0f ? static_cast<dsp::WarpMode>(mode) : dsp::WarpMode::Bend;
  s.removeDc = refs.removeDc;
  s.normalise = refs.normalise;
  s.sampleRate = src.sampleRate;
  out.focus = param(kWtPosition);  // TMM.16: where the voices read (a focused preview rebuilds the frames there first)
  if (sweptParam >= 0 && index == 0) {  // AQ.11
    s.sweep.control = sweptParam == static_cast<int32_t>(kWtFold)    ? dsp::SweepControl::Fold
                      : sweptParam == static_cast<int32_t>(kWtDrive) ? dsp::SweepControl::Drive
                                                                     : dsp::SweepControl::Bias;
    s.sweep.position = out.keys.size() == 1 ? 0.0f : param(kWtPosition);  // (one keyframe is the same everywhere)
    s.denseFrames = dsp::sweepFrames(s.sweep.control);
    // The controls beside it rest at 0 when this is compiled; one that has just moved plays from here until the live
    // path takes over.
    s.bake.fold = param(kWtFold);
    s.bake.drive = param(kWtDrive);
    s.bake.bias = param(kWtBias);
    (s.sweep.control == dsp::SweepControl::Fold ? s.bake.fold : s.sweep.control == dsp::SweepControl::Drive ? s.bake.drive : s.bake.bias) = 0.0f;
    out.focus = -1.0f;
  }
  out.finish();
  uint64_t h = 1469598103934665603ull;
  for (const char c : std::string_view("wavetable/1")) h = mix(h, static_cast<unsigned char>(c));
  h = mix(h, src.data ? src.dataHash : dataHash(*data));
  h = mix(h, s.denseFrames);
  h = mix(h, std::bit_cast<uint32_t>(s.bake.fold + 0.0f));
  h = mix(h, std::bit_cast<uint32_t>(s.bake.warp + 0.0f));
  h = mix(h, std::bit_cast<uint32_t>(s.bake.sync + 0.0f));
  h = mix(h, std::bit_cast<uint32_t>(s.bake.pd + 0.0f));
  h = mix(h, std::bit_cast<uint32_t>(s.bake.drive + 0.0f));
  h = mix(h, std::bit_cast<uint32_t>(s.bake.bias + 0.0f));
  h = mix(h, static_cast<uint64_t>(s.bake.warpMode));
  h = mix(h, (s.removeDc ? 1u : 0u) | (s.normalise ? 2u : 0u) | (s.antiderivative ? 4u : 0u));
  h = mix(h, std::bit_cast<uint64_t>(s.sampleRate));
  if (s.sweep.active()) {
    h = mix(h, static_cast<uint64_t>(s.sweep.control));
    h = mix(h, std::bit_cast<uint32_t>(s.sweep.position + 0.0f));
  }
  out.key = h;
  return Ok{};
}

Type makeType() {
  Type t;
  t.id = "wavetable";
  t.name = "Wavetable";
  t.version = 1;
  t.inputs = kInputs;
  t.params = kParams;
  t.settings = kSettings;
  t.outputs = kOutputs;
  // TMM.10-fix1: the chain feeds x — the note's phase at the note source, a Phase accumulator's phase after one, audio
  // after an audio stage (TMM.8: Shape mode shapes it).
  t.chainInput = static_cast<int32_t>(kWtInX);
  t.resources = &resources;
  t.body = &body;
  t.defaultData = &wavetableDefaultData;
  t.dataProblem = &dataProblemHook;
  t.frameTable = &frameTable;
  t.liveBakeable = true;  // TMM.8: the live path
  t.automaticOversample = true;  // OS.1: os = auto
  // TX.mod-all: no bakedOnly hook: every mode applies a modulated fold / warp / sync live (Type::bakedOnly stays for types
  // whose live path depends on a setting).
  t.tableVariant = &tableVariant;
  t.sweep = &sweepHook;  // AQ.11
  return t;
}

}  // namespace

const Type& wavetableType() noexcept {
  static const Type t = makeType();
  return t;
}

DataPtr wavetableData(const WavetableData& d) {
  std::vector<DataValue> keys;
  keys.reserve(d.keyframes.size());
  for (const WavetableKeyframe& k : d.keyframes) {
    std::vector<std::pair<std::string, DataValue>> f;  // (emplaced: an initializer list would copy the cycle)
    f.reserve(3);
    f.emplace_back("pos", DataValue::num(k.position));
    f.emplace_back("cycle", DataValue::floatArray(k.cycle));
    if (!k.nodes.empty()) f.emplace_back("nodes", DataValue::floatArray(k.nodes));
    keys.push_back(DataValue::record(std::move(f)));
  }
  std::vector<std::pair<std::string, DataValue>> f;
  f.emplace_back("keyframes", DataValue::list(std::move(keys)));
  if (d.keyframes.size() > 1) {
    std::vector<DataValue> gaps;
    for (size_t i = 0; i + 1 < d.keyframes.size(); ++i)
      gaps.push_back(DataValue::str(std::string(i < d.gaps.size() && d.gaps[i] == dsp::GapMode::Crossfade ? kCrossfade
                                                                                                          : kSpectral)));
    f.emplace_back("gaps", DataValue::list(std::move(gaps)));
  }
  if (d.frames != kWtDefaultFrames) f.emplace_back("frames", DataValue::num(d.frames));
  if (d.removeDc) f.emplace_back("removeDc", DataValue::num(1));
  if (d.normalise) f.emplace_back("normalise", DataValue::num(1));
  if (!d.name.empty()) f.emplace_back("name", DataValue::str(d.name));  // WT.7
  return std::make_shared<const DataValue>(DataValue::record(std::move(f)));
}

Result<WavetableData> parseWavetableData(const DataValue& v) {
  DataRefs refs;
  if (std::string e = readRefs(v, refs); !e.empty()) return Error{ErrorCode::InvalidArgument, std::move(e), {}};
  WavetableData d;
  for (const DataValue* k : refs.keys) {
    const DataValue* nodes = k->field("nodes");
    d.keyframes.push_back({static_cast<float>(k->field("pos")->number), k->field("cycle")->floats,
                           nodes != nullptr ? nodes->floats : std::vector<float>{}});
  }
  d.gaps.assign(d.keyframes.size() - 1, dsp::GapMode::Spectral);
  if (refs.gaps != nullptr)
    for (size_t i = 0; i < refs.gaps->items.size(); ++i)
      if (refs.gaps->items[i].text == kCrossfade) d.gaps[i] = dsp::GapMode::Crossfade;
  d.frames = refs.frames;
  d.removeDc = refs.removeDc;
  d.normalise = refs.normalise;
  if (refs.name != nullptr) d.name = refs.name->text;  // WT.7
  return d;
}

std::string wavetableDataProblem(const DataValue& v) {
  DataRefs refs;
  if (std::string e = readRefs(v, refs); !e.empty()) return e;
  // TMM.13-fix1 M6: cycles are audio (the reader checks finiteness; the builder refuses the same bound, so data that
  // reaches it another way never builds a non-finite table). Here, not in readRefs: Type::frameTable runs that per job.
  for (size_t i = 0; i < refs.keys.size(); ++i) {
    const std::vector<float>& c = refs.keys[i]->field("cycle")->floats;
    for (size_t j = 0; j < c.size(); ++j)
      if (!(std::fabs(c[j]) <= dsp::kMaxKeyframeSample))
        return "keyframe " + std::to_string(i) + ": cycle sample " + std::to_string(j) + " is beyond ±64 (a cycle is audio)";
  }
  return {};
}

std::vector<float> wavetableNodeData(const dsp::Curve& c) {
  const uint32_t n = std::clamp<uint32_t>(c.segments, 1, dsp::kMaxCurveSegments);
  std::vector<float> f;
  f.reserve(4 * n + 3);
  f.push_back(static_cast<float>(n));
  for (uint32_t i = 0; i <= n; ++i) f.push_back(static_cast<float>(c.points[i].t));
  for (uint32_t i = 0; i <= n; ++i) f.push_back(static_cast<float>(c.points[i].y));
  for (uint32_t i = 0; i < n; ++i) f.push_back(static_cast<float>(c.shapes[i].shape));
  for (uint32_t i = 0; i < n; ++i) f.push_back(static_cast<float>(c.shapes[i].bend));
  return f;
}

std::optional<dsp::Curve> wavetableNodeCurve(std::span<const float> f) noexcept {
  if (f.size() < 7 || (f.size() - 3) % 4 != 0) return std::nullopt;
  const size_t n = (f.size() - 3) / 4;
  if (n < 1 || n > dsp::kMaxCurveSegments || f[0] != static_cast<float>(n)) return std::nullopt;
  dsp::Curve c;
  c.min = -1.0;
  c.max = 1.0;
  c.preset = dsp::CurvePreset::Custom;
  c.segments = static_cast<uint8_t>(n);
  for (size_t i = 0; i <= n; ++i) c.points[i] = {f[1 + i], f[2 + n + i]};
  for (size_t i = 0; i < n; ++i) {
    const float s = f[3 + 2 * n + i];
    if (!(s >= 0.0f && s < static_cast<float>(dsp::CurveShape::Joined)) || s != std::floor(s)) return std::nullopt;
    c.shapes[i] = {static_cast<dsp::CurveShape>(static_cast<int>(s)), f[3 + 3 * n + i]};
  }
  if (c.points[0].t != 0.0 || c.points[n].t != 1.0 || c.points[0].y != c.points[n].y || !dsp::validCurve(c)) return std::nullopt;
  return c;
}

Result<WavetablePrinted> wavetablePrint(const DataPtr& data, std::span<const double> params,
                                        std::span<const double> settings, double sampleRate) {
  const DataPtr d = data ? data : wavetableDefaultData();
  bool shaped = false;
  for (size_t i = 0; i < kParams.size(); ++i)
    if (kParams[i].bakeable && i < params.size() && std::isfinite(params[i]) && params[i] != kParams[i].def) shaped = true;
  if (!shaped) return Error{ErrorCode::InvalidArgument, "nothing to print: the shaping controls are at their defaults", {}};
  auto parsed = parseWavetableData(*d);
  if (!parsed) return std::move(parsed).error();
  TableSource src;
  src.data = d;
  src.dataHash = dataHash(*d);
  src.params = params;
  src.settings = settings;
  src.sampleRate = sampleRate;
  TableJob job;
  if (Status st = frameTable(src, 0, job); !st) return std::move(st).error();
  // WT.4: only the frame the position reads is baked (one frame's bake, not the table's).
  const uint32_t frames = job.spec.denseFrames;
  const double pos = kWtPosition < params.size() && std::isfinite(params[kWtPosition]) ? std::clamp(params[kWtPosition], 0.0, 1.0) : 0.0;
  const uint32_t f = frames > 1 ? static_cast<uint32_t>(std::lround(pos * (frames - 1))) : 0u;
  auto layout = dsp::frameTableLayout(job.spec.sampleRate);
  if (!layout) return std::move(layout).error();
  auto table = dsp::FrameTable::allocate(layout.value(), frames, job.spec.antiderivative);
  if (!table) return std::move(table).error();
  dsp::FrameTableBuilder b;
  const uint32_t one[1] = {f};
  if (Status st = b.buildFramesInto(job.spec, table.value(), one); !st) return std::move(st).error();
  constexpr uint32_t n = dsp::kKeyframeCycle;
  std::vector<double> re(n, 0.0), im(n, 0.0);
  const std::span<const std::complex<double>> c = b.frameSpectrum(f);
  re[0] = c[0].real();
  for (uint32_t h = 1; h < c.size() && h < n / 2; ++h) {
    re[h] = c[h].real();
    im[h] = c[h].imag();
    re[n - h] = c[h].real();
    im[n - h] = -c[h].imag();
  }
  dsp::fftInPlace(re, im, true);  // x(i/n) = Σ_h c_h·e^(2πih·i/n) (unscaled inverse)
  std::vector<float> cycle(n);
  for (uint32_t i = 0; i < n; ++i) cycle[i] = static_cast<float>(re[i]);

  WavetablePrinted out;
  out.data = std::move(*parsed);
  if (out.data.normalise) {
    // WT.5 (Q?-WT.4-a): Normalise would scale the printed cycle (the shaped, already normalised frame) to a peak of 1
    // again. Instead it is turned off and every keyframe holds what Normalise made of it (its cycle × 1 / peak, as
    // FrameTableBuilder's step 1 scales it), so the table built from the result is the one that sounded. A node form
    // is scaled with its cycle (every segment shape is affine in its end values); one that would leave ±1 (a node
    // between samples above the sampled peak) is dropped.
    out.data.normalise = false;
    for (WavetableKeyframe& k : out.data.keyframes) {
      float peak = 0.0f;
      for (const float v : k.cycle) peak = std::max(peak, std::fabs(v));
      if (!(peak > 0.0f) || peak == 1.0f) continue;
      const double g = 1.0 / peak;
      for (float& v : k.cycle) v = static_cast<float>(v * g);
      if (std::optional<dsp::Curve> nc = wavetableNodeCurve(k.nodes)) {
        bool inside = true;
        for (uint32_t i = 0; i <= nc->segments; ++i) {
          double& y = nc->points[i].y;  // value 2y − 1 (min −1, max 1)
          y = ((2.0 * y - 1.0) * g + 1.0) * 0.5;
          inside = inside && y >= 0.0 && y <= 1.0;
        }
        if (inside && dsp::validCurve(*nc)) k.nodes = wavetableNodeData(*nc);
        else k.nodes.clear();
      } else {
        k.nodes.clear();
      }
    }
  }
  std::vector<WavetableKeyframe>& keys = out.data.keyframes;
  if (out.data.gaps.size() + 1 != keys.size()) out.data.gaps.assign(keys.size() - 1, dsp::GapMode::Spectral);
  const auto u = frames > 1 ? static_cast<float>(static_cast<double>(f) / (frames - 1)) : keys.front().position;
  bool replaced = false;
  for (size_t k = 0; k < keys.size(); ++k)
    if (frames == 1 || std::fabs(keys[k].position - u) <= 1e-6f) {  // (equal positions: a jump; each side takes it)
      keys[k].cycle = cycle;
      keys[k].nodes.clear();
      if (!replaced) out.keyframe = static_cast<uint32_t>(k);
      replaced = true;
    }
  if (!replaced) {
    if (keys.size() >= dsp::kMaxKeyframes) return Error{ErrorCode::InvalidArgument, "a wavetable holds at most 256 keyframes", {}};
    const size_t at = static_cast<size_t>(std::upper_bound(keys.begin(), keys.end(), u,
                                                           [](float v, const WavetableKeyframe& k) { return v < k.position; }) -
                                          keys.begin());
    // The gap the new keyframe splits keeps its mode on both sides; before the first / after the last: Spectral.
    const dsp::GapMode mode = at > 0 && at < keys.size() ? out.data.gaps[at - 1] : dsp::GapMode::Spectral;
    WavetableKeyframe k;
    k.position = u;
    k.cycle = std::move(cycle);
    keys.insert(keys.begin() + static_cast<std::ptrdiff_t>(at), std::move(k));
    if (at > 0 && at < keys.size() - 1) out.data.gaps.insert(out.data.gaps.begin() + static_cast<std::ptrdiff_t>(at - 1), mode);
    else out.data.gaps.insert(at == 0 ? out.data.gaps.begin() : out.data.gaps.end(), mode);
    out.keyframe = static_cast<uint32_t>(at);
  }
  return out;
}

DataPtr wavetableDefaultData() {
  static const DataPtr d = [] {
    WavetableData w;
    const AlignedBuffer<float> sine = dsp::basicCycle(dsp::BasicCycle::Sine);
    w.keyframes.push_back({0.0f, std::vector<float>(sine.span().begin(), sine.span().end())});
    return wavetableData(w);
  }();
  return d;
}

}  // namespace pq::meta
