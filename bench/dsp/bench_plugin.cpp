// VP.4: the plugin op's own cost per block (docs/plans/VP.md "VP.4": target < 1 µs per instance, the plugin excluded).
// 16 pq_test_fx instances (VST3), 256-frame stereo blocks with one changed param each:
//   plugin/slot 16 fx  host::pluginKernel → PluginSlot::process → HostedPlugin's translation → the plugin's process
//   plugin/direct 16 fx the same instances' PluginInstance::process with the same buffers and one param event (the
//                       plugin's own cost and VP.3's format layer)
// The op's overhead per instance per block is (slot − direct) / 16. ns per block (all 16).
// VP.5: pitchout/* — the pitch-out translator (pq/plugins/pitch_out.h) alone, 256-frame blocks: 64 held static notes
// (no event in the block: what a held chord costs), and 16 moving notes (each a Pitch glide every block: 8 points per
// note per block), in Tuning and MPE (MPE holds 15 of the 64: the rest were stolen at their note-ons).
#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "pq/engine/image_host.h"
#include "pq/engine/plugin_slot.h"
#include "pq/plugins/hosted_plugin.h"
#include "pq/plugins/pitch_out.h"
#include "pq/plugins/scanner.h"
#include "pq_bench.h"

namespace {
constexpr uint32_t kFrames = 256, kInstances = 16;
}

void addPluginBenches(pq::bench::Runner& runner) {
  runner.add("plugin", [](pq::bench::Context& ctx) {
    namespace eng = pq::engine;
    const std::string path = std::string(pq_build_test_plugins_dir) + "/pq_test_fx.vst3";
    auto ds = pq::plugins::describeFile(path);
    if (!ds || ds->empty()) return;  // the test plugins are not built
    std::vector<std::unique_ptr<pq::plugins::HostedPlugin>> hosts;
    for (uint32_t k = 0; k < kInstances; ++k) {
      auto h = pq::plugins::HostedPlugin::create(ds->front(), 48000.0, kFrames);
      if (!h) return;
      hosts.push_back(std::move(*h));
    }
    std::vector<float> in(2 * kFrames), out(2 * kFrames);
    for (uint32_t i = 0; i < 2 * kFrames; ++i) in[i] = 0.5f * std::sin(0.01f * static_cast<float>(i));
    eng::ProcessContext pc;
    pc.frames = kFrames;
    // The op's record and operands as the image host builds them: main in L / R, sidechain (zeros), one param triple.
    std::vector<float> zeros(8 * kFrames, 0.0f);
    alignas(32) float hi[8] = {}, lo[8] = {1, 1, 1, 1, 1, 1, 1, 1}, val[8] = {};
    const float* ins[7] = {in.data(), in.data() + kFrames, zeros.data(), zeros.data(), hi, lo, val};
    float* outs[2] = {out.data(), out.data() + kFrames};
    eng::host::RunCtx run;
    run.ctx = &pc;
    std::vector<eng::host::PluginInfo> infos(kInstances);
    std::vector<uint32_t> ids(kInstances, 1);
    std::vector<float> last(kInstances, -1.0f);
    std::vector<eng::PluginParamPoint> points(kInstances);
    for (uint32_t k = 0; k < kInstances; ++k) {
      eng::host::PluginInfo& pi = infos[k];
      pi.run = &run;
      pi.slot = &hosts[k]->slot();
      pi.numOut = 2;
      pi.numParams = 1;
      pi.paramIds = &ids[k];
      pi.last = &last[k];
      pi.points = &points[k];
      pi.zeros = zeros.data();
      pi.audioPattern = 0;
    }
    float g = 0.5f;
    ctx.measure([&] {
      // SW.1 (review SW-B-10): a new block every call, as the engine's: the slot passes a second call for the block it
      // processed through (VP.13a review L7), so a fixed sampleTime measured a pass-through after the first call.
      pc.sampleTime += kFrames;
      g = g == 0.5f ? 0.5001f : 0.5f;  // a changed param every block (a point per instance)
      for (float& v : val) v = g;
      for (uint32_t k = 0; k < kInstances; ++k) {
        pq::dsp::KernelArgs a;
        a.in = ins;
        a.out = outs;
        a.state = &infos[k];
        a.frames = kFrames;
        a.numIn = 7;
        a.numOut = 2;
        eng::host::pluginKernel(a);
      }
      pq::bench::doNotOptimize(out[3]);
    }, 1, "ns/block", "16 fx");

    pq::plugins::PluginEvent ev;
    ev.kind = pq::plugins::PluginEvent::Kind::Param;
    ev.paramId = 1;
    const float* zin[2] = {zeros.data(), zeros.data()};
    ctx.measure([&] {
      ev.value = ev.value == 0.5 ? 0.5001 : 0.5;
      for (uint32_t k = 0; k < kInstances; ++k) {
        pq::plugins::ProcessBlock b;
        b.frames = kFrames;
        b.in = ins;
        b.inChannels = 2;
        b.sidechain = zin;
        b.sidechainChannels = 2;
        b.out = outs;
        b.outChannels = 2;
        b.events = &ev;
        b.eventCount = 1;
        (void)hosts[k]->instance()->process(b);
      }
      pq::bench::doNotOptimize(out[3]);
    }, 1, "ns/block", "direct 16 fx");
  });

  runner.add("pitchout", [](pq::bench::Context& ctx) {
    namespace eng = pq::engine;
    using pq::plugins::PitchOutMode;
    std::vector<pq::plugins::PluginEvent> out(pq::plugins::kMaxEventsPerBlock);
    for (const PitchOutMode m : {PitchOutMode::Tuning, PitchOutMode::Mpe}) {
      const char* name = m == PitchOutMode::Tuning ? "Tuning" : "MPE";
      {  // 64 held static notes
        auto po = std::make_unique<pq::plugins::PitchOut>();
        std::vector<eng::NoteEvent> ons;
        for (uint32_t i = 0; i < 64; ++i) ons.push_back(eng::noteOn(i, i + 1, 100.0f * std::exp2(float(i) / 31.0f), 0.8f));
        const eng::EventList on{ons.data(), uint32_t(ons.size())};
        (void)po->run(m, &on, kFrames, out.data(), 0, uint32_t(out.size()));
        uint32_t n = 0;
        ctx.measure([&] {
          n += po->run(m, nullptr, kFrames, out.data(), 0, uint32_t(out.size()));
          pq::bench::doNotOptimize(n);
        }, 1, "ns/block", std::string(name) + " 64 static");
      }
      {  // 16 moving notes: a new glide for each every block
        auto po = std::make_unique<pq::plugins::PitchOut>();
        std::vector<eng::NoteEvent> ons;
        for (uint32_t i = 0; i < 16; ++i) ons.push_back(eng::noteOn(0, i + 1, 200.0f * std::exp2(float(i) / 31.0f), 0.8f));
        const eng::EventList on{ons.data(), uint32_t(ons.size())};
        (void)po->run(m, &on, kFrames, out.data(), 0, uint32_t(out.size()));
        std::vector<eng::NoteEvent> glides(16);
        const eng::EventList gl{glides.data(), 16};
        uint32_t n = 0, k = 0;
        ctx.measure([&] {
          const float c = (k++ & 1) ? 30.0f : -30.0f;
          for (uint32_t i = 0; i < 16; ++i)
            glides[i] = eng::notePitch(0, i + 1, 200.0f * std::exp2(float(i) / 31.0f + c / 1200.0f), kFrames);
          n += po->run(m, &gl, kFrames, out.data(), 0, uint32_t(out.size()));
          pq::bench::doNotOptimize(n);
        }, 1, "ns/block", std::string(name) + " 16 moving");
      }
    }
  });
}
