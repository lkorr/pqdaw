// Registry atom → dsp kernel mapping (Q14). Kernel atoms share their name with the kernel (the registry was
// renamed where they differed: sample_read_* / sample_pos_*), so the table only spells out the exceptions: inputs
// that are not plain kernel inputs, and atoms that have no kernel.

#include "pq/graph/kernel_map.h"

#include <array>
#include <cstdlib>
#include <string_view>
#include <vector>

namespace pq::graph {

namespace {

using U = ArgUse;

// Plain kernel inputs 0..n-1, shared by every atom whose registry inputs are exactly its kernel inputs.
constexpr ArgMap kPlain[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::Input, 3}, {U::Input, 4}, {U::Input, 5}};

constexpr ArgMap kPulse[] = {{U::InputSeconds, 0}};                                     // period
constexpr ArgMap kTimer[] = {{U::Input, 0}, {U::InputSeconds, 1}};                      // trig, dur
constexpr ArgMap kZ1[] = {{U::Input, 0}, {U::InitZ1, 0}};                               // x, init
constexpr ArgMap kDelay[] = {{U::Input, 0}, {U::InputSeconds, 1}, {U::InitMaxDelaySeconds, 0}};  // x, time, max
constexpr ArgMap kDelayFade[] = {{U::Input, 0}, {U::InputSeconds, 1}, {U::InitMaxDelaySeconds, 0},   // x, time, max,
                                 {U::InputSeconds, 2}, {U::Input, 3}};                                // fade (DT.2), crossfade (DT.4)
constexpr ArgMap kLatency[] = {{U::Input, 0}, {U::Input, 1}, {U::Consumed, 0}};       // x, frames (samples), time
constexpr ArgMap kFollow[] = {{U::Input, 0}, {U::InputSeconds, 1}, {U::InputSeconds, 2}};  // x, attack, release (DY.1)
constexpr ArgMap kWindow[] = {{U::Input, 0}, {U::Consumed, 0}, {U::Consumed, 0}};       // x, time, op (DY.1)
constexpr ArgMap kWavetable[] = {{U::Input, 0}, {U::Resource, 0}};                      // phase, table
constexpr ArgMap kShaper[] = {{U::Input, 0}, {U::Resource, 0}};                         // x, table
constexpr ArgMap kCurve[] = {{U::Input, 0}, {U::Input, 1}, {U::Resource, 0}};           // x, convert, slot (GU.1)
constexpr ArgMap kWavetablePos[] = {{U::Input, 0}, {U::Input, 1}, {U::Resource, 0}};    // phase, position, table
constexpr ArgMap kVoiceTap[] = {{U::Input, 0}, {U::Resource, 0}};                       // x, slot
constexpr ArgMap kSignalTap[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::Input, 3},  // inL, inR, outL, outR,
                                 {U::Resource, 0}};                                            // slot (TX.spectrum)
constexpr ArgMap kTraceTap[] = {{U::Resource, 0}, {U::Input, 0}};                       // slot, x… (MX.7a)
constexpr ArgMap kWavetableLive[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::Input, 3},  // phase, position,
                                     {U::Input, 4}, {U::Input, 5}, {U::Input, 6}, {U::Input, 7},  // warp, fold,
                                     {U::Resource, 0}, {U::Input, 8}, {U::Input, 9}};  // sync, pd, drive, bias (WT.3),
                                                                                       // table, mode, corr
constexpr ArgMap kWavetableShape[] = {{U::Input, 0}, {U::Input, 1}, {U::Resource, 0}};  // x, position, table
constexpr ArgMap kNoise[] = {{U::InitSeed, 0}};                                         // seed
constexpr ArgMap kSampleRead[] = {{U::Resource, 0}, {U::Input, 0}, {U::Input, 1},  // sample, rate, reset,
                                  {U::Input, 2},    {U::Input, 3}, {U::Input, 4},  // start, loopStart, loopEnd,
                                  {U::Input, 5},    {U::Input, 6}, {U::Input, 7},  // fade, pingpong, end (SM.2),
                                  {U::Input, 8},    {U::Input, 9}, {U::Input, 10},  // fadeIn, fadeOut, units,
                                  {U::Input, 11},   {U::Input, 12}};                // tempo, sampleBpm (SM.15)
constexpr ArgMap kSampleSlice[] = {{U::Resource, 0}, {U::Input, 0}, {U::Input, 1}};  // sample, key, units (SM.2)
constexpr ArgMap kSamplePos[] = {{U::Resource, 0}, {U::Input, 0}};                      // sample, pos
constexpr ArgMap kSamplerWarp[] = {{U::Resource, 0}, {U::Input, 0},  {U::Input, 1},  {U::Input, 2},  {U::Input, 3},
                                   {U::Input, 4},    {U::Input, 5},  {U::Input, 6},  {U::Input, 7},  {U::Input, 8},
                                   {U::Input, 9},    {U::Input, 10}, {U::Input, 11}, {U::Input, 12}, {U::Input, 13},
                                   {U::Input, 14},   {U::Input, 15}};  // SM.5: formants, formantOrder
constexpr ArgMap kGranular[] = {{U::Resource, 0}, {U::Input, 0},  {U::Input, 1},  {U::Input, 2},  {U::Input, 3},
                                {U::Input, 4},    {U::Input, 5},  {U::Input, 6},  {U::Input, 7},  {U::Input, 8},
                                {U::Input, 9},    {U::Input, 10}, {U::Input, 11}, {U::Input, 12}, {U::Input, 13},
                                {U::Input, 14},   {U::Input, 15}, {U::Input, 16}, {U::Input, 17}, {U::Input, 18}};  // SM.6
constexpr ArgMap kConvolve[] = {{U::Resource, 0}, {U::Input, 0}, {U::Input, 1}, {U::Input, 2}};  // sample, x, right (CV.1), pos (BR.AA)
constexpr ArgMap kWiden[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}};         // x, xr, g (SI.1)
constexpr ArgMap kTransient[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::InputSeconds, 3}, {U::Input, 4}};  // TD.1
constexpr ArgMap kCrossover[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::Input, 3},  // x, xr, bands, slope,
                                 {U::Input, 4}, {U::Input, 5}, {U::Input, 6}, {U::Input, 7}};  // f1 … f4 (MB.1)
constexpr ArgMap kBandDynamics[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::Input, 3},  // VS.11: x, xr, cutoff, q,
                                    {U::Input, 4}, {U::Input, 5}, {U::Input, 6},                 // gain, threshold, ratio,
                                    {U::InputSeconds, 7}, {U::InputSeconds, 8}, {U::Input, 9}};  // attack, release, mode
constexpr ArgMap kSideBand[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::Input, 3}};  // SI.7: x, xr, lo, hi
constexpr ArgMap kLevelGain[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::Input, 3}, {U::Input, 4},  // MC.1: x, xr, input,
                                 {U::Input, 5}, {U::Input, 6}, {U::InputSeconds, 7}, {U::InputSeconds, 8},    // above, aboveSlope, below,
                                 {U::Input, 9}, {U::Input, 10}, {U::Input, 11}};  // belowSlope, attack, release, amount, knee, detector
constexpr ArgMap kTuningHz[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::Input, 3},  // degree, equave, hz,
                                {U::Input, 4}, {U::Input, 5}, {U::Input, 6}, {U::Input, 7},  // cents, generator, period,
                                {U::Resource, 0},                                            // stretch, reference, table,
                                {U::Input, 8},    {U::Input, 9}};                            // select, node

constexpr ArgMap kGain[] = {{U::Input, 0}, {U::Input, 1}, {U::InputSeconds, 2}, {U::Input, 3}};  // x, g, time, start
constexpr ArgMap kGainAdd[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::InputSeconds, 3},  // acc, x, g, time,
                               {U::Input, 4}};                                                     // start

constexpr ArgMap kSvf[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::Input, 3},  // x, cutoff, q, gain,
                           {U::Input, 4}, {U::Input, 5}, {U::Input, 6}};                 // mode, stages, prewarp
// NZ.1: rate, trig, beat, grid, reset, smooth, colour, density, steps, seed, dist, lanes (all kernel inputs).
constexpr ArgMap kNoiseStep[] = {{U::Input, 0}, {U::Input, 1}, {U::Input, 2}, {U::Input, 3},  {U::Input, 4},  {U::Input, 5},
                                 {U::Input, 6}, {U::Input, 7}, {U::Input, 8}, {U::Input, 9}, {U::Input, 10}, {U::Input, 11}};

struct Special {
  std::string_view atom;
  std::span<const ArgMap> args;
};
constexpr Special kSpecial[] = {
    {"pulse", kPulse},
    {"timer", kTimer},
    {"z1", kZ1},
    {"delay", kDelay},
    {"delay_cubic", kDelay},
    {"delay_allpass", kDelay},
    {"delay_whole", kDelay},
    {"delay_fade", kDelayFade},
    {"latency", kLatency},
    {"wavetable", kWavetable},
    {"shaper", kShaper},
    {"curve", kCurve},
    {"wavetable_pos", kWavetablePos},
    {"voice_tap", kVoiceTap},
    {"signal_tap", kSignalTap},
    {"trace_tap", kTraceTap},
    {"wavetable_live", kWavetableLive},
    {"wavetable_shape", kWavetableShape},
    {"noise", kNoise},
    {"sample_read_linear", kSampleRead},
    {"sample_read_cubic", kSampleRead},
    {"sample_pos_linear", kSamplePos},
    {"sample_pos_cubic", kSamplePos},
    {"sample_slice", kSampleSlice},
    {"sample_scrub", kSamplePos},  // sample, pos
    {"sampler_warp", kSamplerWarp},  // SM.4
    {"granular", kGranular},         // SM.6
    {"convolve", kConvolve},         // CV.1
    {"widen", kWiden},               // SI.1
    {"transient", kTransient},       // TD.1
    {"crossover", kCrossover},       // MB.1
    {"band_dynamics", kBandDynamics},  // VS.11
    {"side_band", kSideBand},          // SI.7
    {"level_gain", kLevelGain},      // MC.1
    {"tuning_hz", kTuningHz},
    {"gain", kGain},
    {"gain_add", kGainAdd},
    {"svf", kSvf},
    {"noise_step", kNoiseStep},
    {"follow", kFollow},
    {"window", kWindow},
};

// Atoms that run another atom's kernel (they differ in what they mean to the compiler, not in what runs). The kernel
// keeps its own registry atom (registryAtomOf).
struct Alias {
  std::string_view atom;
  dsp::Atom kernel;
  std::string_view note;
};
constexpr Alias kAlias[] = {
    // T6.2: the delay line's linear read at time = frames (already samples); the ring is ceil(frames) (the scheduler
    // reads the const); the frames are the latency the path reports (pq/graph/latency.h).
    {"latency", dsp::Atom::DelayLinear,
     "the delay line's kernel at a constant time of `frames` samples (optimise() folds `time` into them)"},
};

struct NoKernel {
  std::string_view atom;  // exact name, or a prefix ending in '.' / '_'
  Lowering lowering;
  std::string_view note;
};
constexpr NoKernel kNoKernel[] = {
    {"channel", Lowering::Structural, "a view of one channel of the input buffer (scheduler)"},
    {"pack", Lowering::Structural, "channels side by side: the inputs are written into one multichannel buffer"},
    {"lead", Lowering::Structural, "x as it is (MX.5): only its frames are reported, as latency (scheduler: an alias)"},
    {"sr", Lowering::Constant, "the sample rate, a const after specialisation"},
    {"voice.", Lowering::Engine, "read from the voice table (T1.8)"},
    {"tune_voices", Lowering::Structural,
     "consumed by infer(): rebinds voice.hz / voice.cents inside the subcircuits of its patch (T2.6)"},
    {"transport.", Lowering::Engine, "read from the transport snapshot in ProcessContext"},
    {"track.in", Lowering::Engine, "the track's input buffers"},
    {"trackInput", Lowering::Engine, "the input buffers bound to a slot"},
    {"sidechain.in", Lowering::Engine, "the device's sidechain buffers"},
    {"send", Lowering::Engine, "accumulates into a bus buffer owned by the engine"},
    {"clipPlayer", Lowering::Engine, "native warp-engine playback (SPEC §9.4), engine-owned state"},
    {"plugin", Lowering::Engine, "one call per block into an engine-owned plugin slot (VP.4)"},
    {"voice_", Lowering::Engine, "reduces across all voice groups of the voice table (T1.8)"},
};

bool matches(std::string_view name, std::string_view pattern) noexcept {
  const char last = pattern.back();
  if (last == '.' || last == '_') return name.starts_with(pattern);
  return name == pattern;
}

struct Table {
  std::vector<KernelMapping> byAtom;
  std::array<AtomId, dsp::kAtomCount> byKernel{};
  std::array<bool, dsp::kAtomCount> hasRegistry{};
};

Table build() {
  const AtomRegistry& reg = AtomRegistry::builtin();
  Table t;
  t.byAtom.resize(reg.size());
  for (AtomId id = 0; id < reg.size(); ++id) {
    const AtomSignature& sig = reg.get(id);
    KernelMapping& m = t.byAtom[id];
    bool handled = false;
    // TMM.2: voice_tap is a kernel sink, not a voice reducer (the "voice_" prefix below).
    for (const NoKernel& nk : sig.name == "voice_tap" ? std::span<const NoKernel>{} : std::span<const NoKernel>(kNoKernel)) {
      if (matches(sig.name, nk.atom)) {
        m.lowering = nk.lowering;
        m.note = nk.note;
        handled = true;
        break;
      }
    }
    if (handled) continue;
    for (const Alias& al : kAlias)
      if (sig.name == al.atom) {
        m.lowering = Lowering::Kernel;
        m.kernel = al.kernel;
        m.note = al.note;
      }
    for (uint32_t k = 0; k < dsp::kAtomCount && m.lowering != Lowering::Kernel; ++k) {
      if (sig.name == dsp::kernelInfo(static_cast<dsp::Atom>(k)).name) {
        m.lowering = Lowering::Kernel;
        m.kernel = static_cast<dsp::Atom>(k);
        t.byKernel[k] = id;
        t.hasRegistry[k] = true;
        break;
      }
    }
    // Every atom is either listed above or has a kernel of the same name; anything else is a table bug that the
    // tests catch (lowering stays Engine with an empty note).
    if (m.lowering != Lowering::Kernel) continue;
    m.args = std::span<const ArgMap>(kPlain, sig.inputs.size() <= std::size(kPlain) ? sig.inputs.size() : 0);
    for (const Special& s : kSpecial)
      if (s.atom == sig.name) m.args = s.args;
    if (!m.note.empty()) continue;  // an alias
    if (sig.name == "eq" || sig.name == "ne") m.note = "real operands only; bool eq/ne are rewritten by infer()";
    else if (sig.name == "pulse" || sig.name == "timer" || sig.name.starts_with("delay") || sig.name == "follow")
      m.note = "durations in seconds are multiplied by sr by the compiler (kernels take samples)";
    else if (sig.name == "window")
      m.note = "time and op set the state (L = max(1, round(time · sr)) frames; the scheduler sizes the ring)";
  }
  return t;
}

const Table& table() {
  static const Table t = build();
  return t;
}

}  // namespace

const KernelMapping& kernelMapping(AtomId atom) noexcept {
  const Table& t = table();
  if (atom >= t.byAtom.size()) std::abort();  // a programming error: AtomIds come from the registry
  return t.byAtom[atom];
}

std::optional<AtomId> registryAtomOf(dsp::Atom kernel) noexcept {
  const auto k = static_cast<uint32_t>(kernel);
  if (k >= dsp::kAtomCount || !table().hasRegistry[k]) return std::nullopt;
  return table().byKernel[k];
}

bool engineRateAtom(AtomId atom) noexcept {
  const KernelMapping& m = kernelMapping(atom);
  return m.lowering == Lowering::Kernel &&
         (m.kernel == dsp::Atom::NoiseStep || dsp::kernelInfo(m.kernel).resource == dsp::Resource::Sample);
}

bool baseRateNode(AtomId atom) noexcept {
  const KernelMapping& m = kernelMapping(atom);
  return m.lowering == Lowering::Kernel &&
         (m.kernel == dsp::Atom::Noise || dsp::kernelInfo(m.kernel).resource == dsp::Resource::SignalTap);
}

bool displayTap(AtomId atom) noexcept {
  const KernelMapping& m = kernelMapping(atom);
  if (m.lowering != Lowering::Kernel) return false;
  const dsp::Resource r = dsp::kernelInfo(m.kernel).resource;
  return r == dsp::Resource::SignalTap || r == dsp::Resource::VoiceTap;
}

}  // namespace pq::graph
