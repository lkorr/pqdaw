// RtScope allocation-trap tests: every leaf-atom kernel (every atom × lane count × Spl combination) and
// initState run without heap allocation.

#include <doctest/doctest.h>

#include <string>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/core/alloc_trap.h"
#include "pq/dsp/atoms.h"
#include "pq/dsp/conv_irs.h"
#include "pq/dsp/convolve.h"
#include "pq/dsp/curve.h"
#include "pq/core/voice_tap.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/dsp/frame_table_slot.h"
#include "pq/dsp/sample_slot.h"
#include "pq/dsp/tables.h"
#include "pq/dsp/tuning_table.h"

using pq::alloc_trap::countRtViolations;
using pq::dsp::Atom;

TEST_CASE("rt: every atom kernel and initState are allocation-free") {
  REQUIRE(pq::alloc_trap::installed());
  constexpr uint32_t kFrames = 67;  // not a multiple of 8: exercises the scalar tails too
  constexpr uint32_t kMaxIn = 19, kMaxOut = 4;  // granular has 19 inputs (SM.6)

  // Resources and buffers are built outside the RtScope (that allocates by design).
  const auto cycle = pq::dsp::Wavetable::basicCycle(pq::dsp::BasicShape::Saw, 256);
  auto wt = pq::dsp::Wavetable::build(cycle.span());
  REQUIRE(wt.ok());
  std::vector<float> pts = {-1.0f, -0.5f, 0.0f, 0.5f, 1.0f};
  auto sh = pq::dsp::ShaperTable::build(pts, -1.0f, 1.0f);
  REQUIRE(sh.ok());
  // SM.2: a stereo sample slot with two mip levels (the kernels' level and stereo paths).
  std::vector<float> smp(300, 0.25f), smpR(300, -0.25f);
  auto sd = pq::dsp::SampleData::build(smp, smpR, 2);
  REQUIRE(sd.ok());
  pq::EpochReclaimer sampleReclaimer(1);
  pq::dsp::SampleSlot sampleSlot;
  REQUIRE(sampleSlot.publish(pq::dsp::SampleData::source(sd.value(), 44100.0, {10.0f, 100.0f}), 48000.0, sampleReclaimer).ok());
  sampleSlot.setConvolver(pq::dsp::ConvEngine::build(pq::dsp::builtinIr(pq::dsp::kConvDefaultBuiltin, 48000.0)), sampleReclaimer);  // CV.1: convolve
  // T2.6: a 2-note MOS table (one interval: degree 1 = g − ⌊g/P⌋·P), so tuning_hz takes its lookup paths.
  const double bounds[] = {0.0, 1.0}, windows[] = {1e-6, 1e-6};
  const int32_t tk[] = {0, 1}, tm[] = {0, 0}, tinv[] = {0, 1};
  const int8_t tsides[] = {1, 1};
  auto shape = pq::dsp::TuningShape::build(pq::dsp::TuningTableKind::Mos, 2, bounds, tk, tm, tinv, tsides, windows);
  REQUIRE(shape.ok());
  pq::dsp::TuningDefinition tdef;
  tdef.generator = 700.0;
  auto tt = pq::dsp::TuningTable::build(shape.value(), tdef);
  REQUIRE(tt.ok());

  // TMM.2: a frame-table slot and a voice tap, both read (so the kernels write their taps).
  const auto sine = pq::dsp::basicCycle(pq::dsp::BasicCycle::Sine);
  const pq::dsp::Keyframe key{0.0f, sine.span()};
  pq::dsp::FrameTableSpec fspec;
  fspec.keyframes = std::span<const pq::dsp::Keyframe>(&key, 1);
  fspec.denseFrames = 2;
  pq::dsp::FrameTableBuilder fb;
  auto ft = fb.build(fspec);
  REQUIRE(ft.ok());
  pq::dsp::FrameTableSlot slot(std::make_shared<const pq::dsp::FrameTable>(std::move(ft.value())));
  slot.tap()->addReader();
  pq::VoiceTap tap(pq::VoiceTapConfig{});
  tap.addReader();
  // GU.1: a curve slot holding 16 segments of every shape (the kernel's search, gathers and blends).
  pq::dsp::Curve curve = pq::dsp::curvePreset(pq::dsp::CurvePreset::Linear, -3.0, 5.0);
  curve.segments = 16;
  for (uint32_t i = 0; i <= 16; ++i) curve.points[i] = {static_cast<double>(i) / 16.0, (i % 3) / 2.0};
  for (uint32_t i = 0; i < 16; ++i) curve.shapes[i] = {static_cast<pq::dsp::CurveShape>(i % 5), 1.5};
  curve.step = 0.25;
  REQUIRE(pq::dsp::validCurve(curve));
  pq::dsp::CurveSlot curveSlot(pq::dsp::compileCurve(curve));

  std::vector<pq::AlignedBuffer<float>> in, out;
  for (uint32_t i = 0; i < kMaxIn; ++i) in.emplace_back(static_cast<size_t>(kFrames) * 8);
  for (uint32_t o = 0; o < kMaxOut; ++o) out.emplace_back(static_cast<size_t>(kFrames) * 8);
  pq::AlignedBuffer<float> state(1 << 16);
  const float* inPtrs[kMaxIn];
  float* outPtrs[kMaxOut];
  for (uint32_t o = 0; o < kMaxOut; ++o) outPtrs[o] = out[o].data();

  uint64_t kernelsRun = 0;
  for (uint32_t ai = 0; ai < pq::dsp::kAtomCount; ++ai) {
    const auto a = static_cast<Atom>(ai);
    const auto& info = pq::dsp::kernelInfo(a);
    const uint32_t nIn = info.variadicIn ? 4u : info.numIn;
    const uint32_t nOut = info.variadicOut ? 3u : info.numOut;
    for (uint32_t i = 0; i < nIn; ++i) {
      const bool isBool = (info.boolIn >> i) & 1u;
      for (uint32_t k = 0; k < kFrames * 8; ++k)
        in[i][k] = isBool ? pq::dsp::boolMask((k / 8) % 3 == 0) : (i == 0 ? 0.25f + 0.001f * static_cast<float>(k % 50) : 2.0f);
      inPtrs[i] = in[i].data();
    }
    const void* resource = info.resource == pq::dsp::Resource::Wavetable ? static_cast<const void*>(&wt->view())
                           : info.resource == pq::dsp::Resource::Shaper  ? static_cast<const void*>(&sh->view())
                           : info.resource == pq::dsp::Resource::Sample  ? static_cast<const void*>(&sampleSlot)
                           : info.resource == pq::dsp::Resource::Tuning  ? static_cast<const void*>(&tt->view())
                           : info.resource == pq::dsp::Resource::FrameTable ? static_cast<const void*>(&slot)
                           : info.resource == pq::dsp::Resource::VoiceTap   ? static_cast<const void*>(&tap)
                           : info.resource == pq::dsp::Resource::Curve      ? static_cast<const void*>(&curveSlot)
                                                                            : nullptr;
    const uint32_t specMax = info.variadicIn ? 15u : info.splSpecMask;
    for (uint32_t lanes : {1u, 8u}) {
      pq::dsp::StateInit init;
      init.lanes = lanes;
      init.maxDelayFrames = 64;
      init.seed = ai;
      REQUIRE(pq::dsp::stateBytes(a, init) <= state.size() * sizeof(float));
      for (uint32_t m = 0; m <= specMax; ++m) {
        const uint32_t splMask = m | info.splRequired;
        const pq::dsp::KernelFn fn = pq::dsp::findKernel(a, lanes, splMask);
        if (lanes == 8 && info.oneLane) {  // CV.1: convolve (global audio) has no 8-lane kernel
          CHECK(fn == nullptr);
          continue;
        }
        REQUIRE(fn != nullptr);
        pq::dsp::KernelArgs args{inPtrs, outPtrs, state.data(), resource, kFrames, static_cast<uint16_t>(nIn),
                                 static_cast<uint16_t>(nOut), splMask};
        bool lookupsOk = false;
        const uint64_t violations = countRtViolations([&] {
          // Lookups are RT-safe too (table reads), so a voice or region can switch kernels at a block boundary.
          lookupsOk = pq::dsp::findKernel(a, lanes, splMask) == fn && pq::dsp::kernelInfo(a).name == info.name &&
                      (pq::dsp::stateBytes(a, init) != 0) == (info.stateSize != 0);
          pq::dsp::initState(a, state.data(), init);
          fn(args);
          fn(args);
          args.frames = 0;
          fn(args);
        });
        CHECK(lookupsOk);
        CHECK_MESSAGE(violations == 0, std::string(info.name) << " lanes=" << lanes << " spl=" << splMask);
        ++kernelsRun;
      }
    }
  }
  CHECK(kernelsRun > 400);
  CHECK(slot.tap()->written(0) > 0);
  CHECK(tap.written(0) > 0);
  slot.tap()->removeReader();
  tap.removeReader();
}
