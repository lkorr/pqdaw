// The Convolver engine (CV.1): pq/meta/convolver.h.
#include "pq/meta/convolver.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <string>

namespace pq::meta {

namespace {

constexpr std::array<InputSpec, 1> kInputs = {{{"in", "In", InputDefault::Zero, graph::Kind::Real, Reads::Signal}}};
constexpr std::array<OutputSpec, 1> kOutputs = {{{"out", graph::kWidthStereo}}};

// Body node ids (the convolve atom's fixed: its state key survives every re-expansion).
enum : uint32_t { kConv, kLeft, kRight, kIndex0, kIndex1, kPack };

constexpr const char* kPrepFields[] = {"start", "length", "stretch", "decay", "reverse"};

Status body(Builder& bld) {
  using P = Builder::PortRef;
  const P in = bld.input(0);
  // channel(x, 1) of a mono x is x (the scheduler's channel view): a mono input feeds both channels.
  const P l = bld.atom("channel", {in, bld.konst(0.0, kIndex0)}, kLeft);
  const P r = bld.atom("channel", {in, bld.konst(1.0, kIndex1)}, kRight);
  const P c = bld.atom("convolve", {bld.slot(0), l, r}, kConv);
  bld.bind(c, "wet");
  bld.output(0, bld.atom("pack", {c, P{c.node, 1}}, kPack, 2));
  return Ok{};
}

std::vector<ResourceRequest> resources(std::span<const double>) {
  ResourceRequest r{ResourceKind::Sample, 0};
  r.convolve = true;
  return {r};
}

DataPtr defaultData() { return convolverData(0); }

std::string dataProblem(const DataValue& v) {
  if (v.kind != DataValue::Kind::Record) return "convolver data must be a record";
  const DataValue* s = v.field("sample");
  if (s == nullptr || s->kind != DataValue::Kind::Number || !(s->number >= 0.0) || s->number > 4294967295.0 ||
      s->number != std::floor(s->number))
    return "convolver data: `sample` must be a sample id (a whole number ≥ 0)";
  for (const char* f : kPrepFields)
    if (const DataValue* x = v.field(f); x != nullptr && (x->kind != DataValue::Kind::Number || !std::isfinite(x->number)))
      return std::string("convolver data: `") + f + "` must be a number";
  return {};
}

std::vector<uint32_t> sampleRefs(const DataValue& data) {
  const uint32_t s = convolverSample(&data);
  return s != 0 ? std::vector<uint32_t>{s} : std::vector<uint32_t>{};
}

SampleBinding sampleBinding(const DataValue* data, uint32_t index) {
  if (index != 0) return {};
  SampleBinding b;
  b.sample = convolverSample(data);
  b.prep = convolverPrepVector(convolverPrep(data));
  return b;
}

Type makeType() {
  Type t;
  t.id = "convolver";
  t.name = "Convolver";
  t.version = 1;
  t.inputs = kInputs;
  t.outputs = kOutputs;
  t.chainInput = 0;
  t.resources = &resources;
  t.body = &body;
  t.defaultData = &defaultData;
  t.dataProblem = &dataProblem;
  t.sampleRefs = &sampleRefs;
  t.sampleBinding = &sampleBinding;
  return t;
}

double number(const DataValue* data, std::string_view name, double def) noexcept {
  const DataValue* x = data != nullptr ? data->field(name) : nullptr;
  return x != nullptr && x->kind == DataValue::Kind::Number && std::isfinite(x->number) ? x->number : def;
}

}  // namespace

const Type& convolverType() noexcept {
  static const Type t = makeType();
  return t;
}

uint32_t convolverSample(const DataValue* data) noexcept {
  const double s = number(data, "sample", 0.0);
  return s >= 0.0 && s <= 4294967295.0 ? static_cast<uint32_t>(s) : 0u;
}

dsp::ConvPrep convolverPrep(const DataValue* data) noexcept {
  dsp::ConvPrep p;
  p.start = std::max(0.0, number(data, "start", 0.0));
  p.length = std::max(0.0, number(data, "length", 0.0));
  p.stretch = std::clamp(number(data, "stretch", 1.0), 0.5, 2.0);
  p.decay = std::max(0.0, number(data, "decay", 0.0));
  p.reverse = number(data, "reverse", 0.0) >= 0.5;
  return p;
}

DataPtr convolverData(uint32_t sample, const dsp::ConvPrep& prep) {
  return std::make_shared<const DataValue>(DataValue::record({{"sample", DataValue::num(static_cast<double>(sample))},
                                                              {"start", DataValue::num(prep.start)},
                                                              {"length", DataValue::num(prep.length)},
                                                              {"stretch", DataValue::num(prep.stretch)},
                                                              {"decay", DataValue::num(prep.decay)},
                                                              {"reverse", DataValue::num(prep.reverse ? 1.0 : 0.0)}}));
}

DataPtr convolverWith(const DataValue* data, std::string_view name, DataValue v) {
  DataValue out = data != nullptr && data->kind == DataValue::Kind::Record ? *data : *convolverData(0);
  for (auto& [k, x] : out.fields)
    if (k == name) {
      x = std::move(v);
      return std::make_shared<const DataValue>(std::move(out));
    }
  out.fields.emplace_back(std::string(name), std::move(v));
  std::sort(out.fields.begin(), out.fields.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  return std::make_shared<const DataValue>(std::move(out));
}

std::vector<float> convolverPrepVector(const dsp::ConvPrep& p) {
  return {static_cast<float>(p.start), static_cast<float>(p.length), static_cast<float>(p.stretch),
          static_cast<float>(p.decay), p.reverse ? 1.0f : 0.0f};
}

dsp::ConvPrep convolverPrepOf(const std::vector<float>& v) noexcept {
  dsp::ConvPrep p;
  if (v.size() < 5) return p;
  p.start = v[0];
  p.length = v[1];
  p.stretch = v[2];
  p.decay = v[3];
  p.reverse = v[4] >= 0.5f;
  return p;
}

}  // namespace pq::meta
