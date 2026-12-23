// The Imager EQ engine (SI.1): pq/meta/imager.h.
#include "pq/meta/imager.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace pq::meta {

namespace {

// BR.AA: scale, a runtime value (unwired: 1, the curve as drawn): the family position of the convolve atom.
constexpr std::array<InputSpec, 2> kInputs = {{{"in", "In", InputDefault::Zero, graph::Kind::Real, Reads::Signal},
                                               {"scale", "Scale", InputDefault::One, graph::Kind::Real, Reads::Signal}}};
// Width INFERRED, not "stereo": a meta module with a fixed-width output is handed the MID of a wider cable (the
// document lowering's takesMid rule) — this one must get both channels. (The body's pack is two channels either way.)
constexpr std::array<OutputSpec, 1> kOutputs = {{{"out", graph::kWidthInfer}}};
constexpr std::array<SettingSpec, 1> kSettings = {{{"mode", "Phase", 1.0, 0.0, 1.0, 2}}};  // BR17.G: Minimum (zero latency) by default

// The face's Boost switch (a data knob: a change re-designs the filters once per gesture).
constexpr DataFieldSpec kDataFields[] = {
    {"boost", "Boost", 1.0, 0.0, 1.0, 2, dsp::CurvePreset::Linear, 0.0, dsp::CurveUnit::None},
};

// Body node ids (the convolve atom's fixed: its state key survives every re-expansion).
enum : uint32_t { kConv, kLeft, kRight, kIndex0, kIndex1, kPack, kLead, kLeadFrames, kLeadTime, kPosMul, kPosAdd, kPosK, kPosOff };

Status body(Builder& bld) {
  using P = Builder::PortRef;
  const P in = bld.input(0);
  const P l = bld.atom("channel", {in, bld.konst(0.0, kIndex0)}, kLeft);
  const P r = bld.atom("channel", {in, bld.konst(1.0, kIndex1)}, kRight);
  // BR.AA: the family position (pq/dsp/imager.h imagerFamilyPos; the engine clamps it): (scale + 2) / step.
  const double perStep = 1.0 / dsp::imagerFamilyStep(bld.setting(0) >= 0.5 ? dsp::ImagerMode::Minimum : dsp::ImagerMode::Linear);
  const P scaled = bld.atom("mul", {bld.input(1), bld.konst(perStep, kPosK)}, kPosMul);
  const P pos = bld.atom("add", {scaled, bld.konst(-dsp::kImagerMinScale * perStep, kPosOff)}, kPosAdd);
  const P c = bld.atom("convolve", {bld.slot(0), l, r, pos}, kConv);
  bld.bind(c, "eq");
  const P out = bld.atom("pack", {c, P{c.node, 1}}, kPack, 2);
  if (bld.setting(0) >= 0.5) {  // Minimum: no latency
    bld.output(0, out);
    return Ok{};
  }
  // Linear: the FIR pair's delay (round(kImagerLatencySeconds · sr) frames, the design's h) reported as latency.
  bld.output(0, bld.atom("lead", {out, bld.konst(0.0, kLeadFrames), bld.konst(dsp::kImagerLatencySeconds, kLeadTime)}, kLead));
  return Ok{};
}

std::vector<ResourceRequest> resources(std::span<const double> settings, std::span<const uint8_t>) {
  ResourceRequest r{ResourceKind::Sample, 0};
  r.convolve = true;
  r.imager = imagerMode(settings) == dsp::ImagerMode::Minimum ? 2 : 1;
  return {r};
}

DataPtr defaultData() { return imagerData({}); }

bool isNumber(const DataValue* v) noexcept {
  return v != nullptr && v->kind == DataValue::Kind::Number && std::isfinite(v->number);
}

std::string dataProblem(const DataValue& v) {
  if (v.kind != DataValue::Kind::Record) return "imager data must be a record";
  for (const char* f : {"boost"})
    if (const DataValue* x = v.field(f); x != nullptr && !isNumber(x)) return std::string("imager data: `") + f + "` must be a number";
  if (const DataValue* nodes = v.field("nodes"); nodes != nullptr) {
    if (nodes->kind != DataValue::Kind::List) return "imager data: `nodes` must be a list";
    if (nodes->items.size() > dsp::kImagerMaxNodes) return "imager data: at most " + std::to_string(dsp::kImagerMaxNodes) + " nodes";
    for (const DataValue& n : nodes->items)
      if (n.kind != DataValue::Kind::Record || !isNumber(n.field("freq")) || !isNumber(n.field("pan")))
        return "imager data: a node must be a record of numbers `freq` and `pan`";
  }
  return {};
}

SampleBinding sampleBinding(const DataValue* data, uint32_t index) {
  if (index != 0) return {};
  SampleBinding b;
  b.prep = imagerPrepVector(imagerCurve(data));
  return b;
}

Type makeType() {
  Type t;
  t.id = kImagerType;
  t.name = "Imager EQ";
  t.version = 1;
  t.inputs = kInputs;
  t.outputs = kOutputs;
  t.settings = kSettings;
  t.dataFields = kDataFields;
  t.chainInput = 0;
  t.resources = &resources;
  t.body = &body;
  t.defaultData = &defaultData;
  t.dataProblem = &dataProblem;
  t.sampleBinding = &sampleBinding;
  return t;
}

DataValue nodesValue(const std::vector<dsp::ImagerNode>& nodes) {
  std::vector<DataValue> items;
  items.reserve(nodes.size());
  for (const dsp::ImagerNode& n : nodes)
    items.push_back(DataValue::record({{"freq", DataValue::num(n.freq)}, {"pan", DataValue::num(n.pan)}}));
  return DataValue::list(std::move(items));
}

}  // namespace

const Type& imagerType() noexcept {
  static const Type t = makeType();
  return t;
}

dsp::ImagerCurve imagerCurve(const DataValue* data) {
  dsp::ImagerCurve c;
  if (data == nullptr || data->kind != DataValue::Kind::Record) return c;
  if (const DataValue* b = data->field("boost"); isNumber(b)) c.boost = b->number >= 0.5;
  if (const DataValue* nodes = data->field("nodes"); nodes != nullptr && nodes->kind == DataValue::Kind::List) {
    for (const DataValue& n : nodes->items) {
      const DataValue* f = n.field("freq");
      const DataValue* p = n.field("pan");
      if (isNumber(f) && isNumber(p)) c.nodes.push_back({f->number, p->number});
    }
    dsp::sanitiseImagerNodes(c.nodes);
  }
  return c;
}

DataPtr imagerData(dsp::ImagerCurve curve) {
  dsp::sanitiseImagerNodes(curve.nodes);
  return std::make_shared<const DataValue>(
      DataValue::record({{"boost", DataValue::num(curve.boost ? 1.0 : 0.0)},
                         {"nodes", nodesValue(curve.nodes)}}));
}

DataPtr imagerWithNodes(const DataValue* data, std::vector<dsp::ImagerNode> nodes) {
  dsp::ImagerCurve c = imagerCurve(data);
  c.nodes = std::move(nodes);
  return imagerData(std::move(c));
}

dsp::ImagerMode imagerMode(std::span<const double> settings) noexcept {
  return settings.empty() || settings[0] >= 0.5 ? dsp::ImagerMode::Minimum : dsp::ImagerMode::Linear;  // (BR17.G: Minimum the default)
}

std::vector<float> imagerPrepVector(const dsp::ImagerCurve& curve) {
  std::vector<float> v;
  v.reserve(1 + 2 * curve.nodes.size());
  v.push_back(curve.boost ? 1.0f : 0.0f);
  for (const dsp::ImagerNode& n : curve.nodes) {
    v.push_back(static_cast<float>(n.freq));
    v.push_back(static_cast<float>(n.pan));
  }
  return v;
}

dsp::ImagerCurve imagerCurveOf(const std::vector<float>& prep) {
  dsp::ImagerCurve c;
  if (prep.empty()) return c;
  c.boost = prep[0] >= 0.5f;
  for (size_t i = 1; i + 1 < prep.size(); i += 2) c.nodes.push_back({prep[i], prep[i + 1]});
  dsp::sanitiseImagerNodes(c.nodes);
  return c;
}

}  // namespace pq::meta
