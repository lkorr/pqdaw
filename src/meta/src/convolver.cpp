// The Convolver engine (CV.1; CV.2: the built-in choice, the data knobs, the IR key): pq/meta/convolver.h.
#include "pq/meta/convolver.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <string>

namespace pq::meta {

namespace {

constexpr std::array<InputSpec, 1> kInputs = {{{"in", "In", InputDefault::Zero, graph::Kind::Real, Reads::Signal}}};
// SI.1: the width INFERRED, not "stereo" — a meta module with a fixed-width output is handed the MID of a stereo cable
// (the document lowering's takesMid rule), which put a left-only input's reverb on both sides. The body's pack is two
// channels either way.
constexpr std::array<OutputSpec, 1> kOutputs = {{{"out", graph::kWidthInfer}}};

// Body node ids (the convolve atom's fixed: its state key survives every re-expansion).
enum : uint32_t { kConv, kLeft, kRight, kIndex0, kIndex1, kPack };

constexpr const char* kNumberFields[] = {"start", "length", "stretch", "decay", "reverse", "builtin"};

// CV.2: the face's knobs over the prep params (Start / Length / Decay in seconds, Stretch a ratio, Reverse a switch).
constexpr DataFieldSpec kDataFields[] = {
    {"start", "Start", 0.0, 0.0, 10.0, 0, dsp::CurvePreset::Exp0, 9.0, dsp::CurveUnit::Seconds},
    {"length", "Length", dsp::kConvMaxSeconds, 0.01, dsp::kConvMaxSeconds, 0, dsp::CurvePreset::Exponential, 0.0,
     dsp::CurveUnit::Seconds, "Full"},  // (the top: the whole IR from Start)
    {"stretch", "Stretch", 1.0, 0.5, 2.0, 0, dsp::CurvePreset::Octave, 0.0, dsp::CurveUnit::None},
    {"decay", "Decay", dsp::kConvMaxSeconds, 0.05, dsp::kConvMaxSeconds, 0, dsp::CurvePreset::Exponential, 0.0,
     dsp::CurveUnit::Seconds, "Off"},  // (the top: no extra fade)
    {"reverse", "Reverse", 0.0, 0.0, 1.0, 2, dsp::CurvePreset::Linear, 0.0, dsp::CurveUnit::None},
};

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

std::vector<ResourceRequest> resources(std::span<const double>, std::span<const uint8_t>) {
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
  for (const char* f : kNumberFields)
    if (const DataValue* x = v.field(f); x != nullptr && (x->kind != DataValue::Kind::Number || !std::isfinite(x->number)))
      return std::string("convolver data: `") + f + "` must be a number";
  return {};
}

std::vector<uint32_t> sampleRefs(const DataValue& data) {
  const uint32_t s = convolverSample(&data);
  return s != 0 ? std::vector<uint32_t>{s} : std::vector<uint32_t>{};
}

DataPtr mapSamples(const DataValue& data, std::span<const std::pair<uint32_t, uint32_t>> ids) {
  const uint32_t s = convolverSample(&data);
  for (const auto& [from, to] : ids)
    if (from == s && s != 0) return from != to ? convolverWith(&data, "sample", DataValue::num(to)) : nullptr;
  return nullptr;
}

SampleBinding sampleBinding(const DataValue* data, uint32_t index) {
  if (index != 0) return {};
  SampleBinding b;
  b.sample = convolverSample(data);
  b.prep = convolverPrepVector(convolverPrep(data), convolverBuiltin(data));
  return b;
}

Type makeType() {
  Type t;
  t.id = "convolver";
  t.name = "Convolver";
  t.version = 1;
  t.inputs = kInputs;
  t.outputs = kOutputs;
  t.dataFields = kDataFields;
  t.chainInput = 0;
  t.resources = &resources;
  t.body = &body;
  t.defaultData = &defaultData;
  t.dataProblem = &dataProblem;
  t.sampleRefs = &sampleRefs;
  t.mapSamples = &mapSamples;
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

dsp::ConvPrep convolverDefaultPrep() noexcept {
  dsp::ConvPrep p;
  p.length = dsp::kConvMaxSeconds;
  p.decay = dsp::kConvMaxSeconds;
  return p;
}

uint32_t convolverSample(const DataValue* data) noexcept {
  const double s = number(data, "sample", 0.0);
  return s >= 0.0 && s <= 4294967295.0 ? static_cast<uint32_t>(s) : 0u;
}

dsp::ConvBuiltin convolverBuiltin(const DataValue* data) noexcept {
  return dsp::convBuiltinOf(number(data, "builtin", static_cast<double>(dsp::kConvDefaultBuiltin)));
}

dsp::ConvPrep convolverPrep(const DataValue* data) noexcept {
  const dsp::ConvPrep d = convolverDefaultPrep();
  dsp::ConvPrep p;
  p.start = std::max(0.0, number(data, "start", d.start));
  p.length = std::max(0.0, number(data, "length", d.length));
  p.stretch = std::clamp(number(data, "stretch", d.stretch), 0.5, 2.0);
  p.decay = std::max(0.0, number(data, "decay", d.decay));
  p.reverse = number(data, "reverse", 0.0) >= 0.5;
  return p;
}

DataPtr convolverData(uint32_t sample, const dsp::ConvPrep& prep, dsp::ConvBuiltin builtin) {
  return std::make_shared<const DataValue>(DataValue::record({{"builtin", DataValue::num(static_cast<double>(builtin))},
                                                              {"decay", DataValue::num(prep.decay)},
                                                              {"length", DataValue::num(prep.length)},
                                                              {"reverse", DataValue::num(prep.reverse ? 1.0 : 0.0)},
                                                              {"sample", DataValue::num(static_cast<double>(sample))},
                                                              {"start", DataValue::num(prep.start)},
                                                              {"stretch", DataValue::num(prep.stretch)}}));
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

std::vector<float> convolverPrepVector(const dsp::ConvPrep& p, dsp::ConvBuiltin builtin) {
  return {static_cast<float>(p.start), static_cast<float>(p.length), static_cast<float>(p.stretch),
          static_cast<float>(p.decay), p.reverse ? 1.0f : 0.0f, static_cast<float>(builtin)};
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

dsp::ConvBuiltin convolverBuiltinOf(const std::vector<float>& v) noexcept {
  return v.size() < 6 ? dsp::kConvDefaultBuiltin : dsp::convBuiltinOf(v[5]);
}

uint64_t convolverIrKey(const SampleBinding& b) noexcept {
  uint64_t h = 1469598103934665603ull;  // FNV-1a over the sample and the prep floats' bits
  auto mix = [&](uint32_t x) {
    for (int i = 0; i < 4; ++i) {
      h ^= (x >> (8 * i)) & 0xFFu;
      h *= 1099511628211ull;
    }
  };
  mix(b.sample);
  for (const float f : b.prep) mix(std::bit_cast<uint32_t>(f));
  return h;
}

uint64_t convolverIrKey(const DataValue* data) { return convolverIrKey(sampleBinding(data, 0)); }

}  // namespace pq::meta
