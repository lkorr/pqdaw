#pragma once

// The interpreter backend (T1.7, SPEC §7.4 step 6): a graph::Schedule → a ProgramImage that runs a flat array of
// prebuilt op records {KernelFn, KernelArgs} (pq/dsp/kernel.h). Everything is resolved when the image is built
// (off the audio thread: this allocates): every operand pointer (scratch buffer, param/const pattern, state block,
// resource), every kernel specialisation (lanes × Spl mask), and one copy of the voice stages' records per voice
// group (per-group buffers and state). process() then only
//   - splats the param block (clamped to declared ranges) and the global param-rate sources into 8-float patterns,
//     and points the records that read engine data (root inputs, voice.* buffers, track/sidechain input) at this
//     block's buffers (one pointer store per use: no copies);
//   - runs each stage: Control regions once (frames = 1, 8 lanes), Block regions block-wise, Loop regions per
//     sample or per sub-block (each Blk operand re-pointed at t·lanes before the call), voice stages once per
//     active voice group; reducers (voice_sum …) accumulate over the groups' active lanes, sends add into buses;
//   - solves `solve` blocks per frame (Loop) or once per block (Control) with Newton (pq/engine/newton.h, shared
//     with the JIT): the Jacobian from forward-mode tangents carried through one body evaluation (finite differences
//     with a step relative to the unknown for bodies without tangent rules, and for a lane whose tangent Jacobian is
//     not finite), the n×n system per lane by Gaussian elimination with partial pivoting; a lane whose step is not
//     finite (singular J, NaN) keeps its value for that iteration. After the last iteration the body runs once
//     more, so values read after the block match the solution; an unknown without an initial guess starts from
//     the previous frame's solution (docs/QUESTIONS.md Q46, Q53).
// Cost: one indirect call per op per block (Block regions), per sub-block (Loop) or per Newton evaluation (solve
// bodies), never a virtual call; see bench/RESULTS.md (T1.7).

#include <atomic>
#include <cstdint>
#include <memory>
#include <span>

#include "pq/core/result.h"
#include "pq/core/tap_ring.h"
#include "pq/core/voice_tap.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/frame_table_slot.h"
#include "pq/dsp/sample_slot.h"
#include "pq/dsp/tables.h"
#include "pq/dsp/tuning_table.h"
#include "pq/engine/plugin_slot.h"
#include "pq/engine/program_image.h"
#include "pq/graph/schedule.h"

namespace pq::engine {

// Tables the patch's wavetable / shaper / sample / tuning_hz atoms name by index (their `table` / `sample` const).
// They must outlive the image. An index without a table reads the built-in default: a 2048-point sine wavetable (a
// wavetable index ≥ dsp::kBuiltinWavetableBase: that built-in waveform, T4.12), the identity shaper on [−1, 1], a
// silent one-frame sample; a tuning_hz without a table passes its fallback hz / cents through (T2.6).
// TMM.2: frame-table slots (wavetable_pos; a missing one reads the built-in one-frame sine table for the image's
// sample rate, which has a voice tap nobody reads) and voice taps (voice_tap; a missing one: nothing is written). Slot
// ids come from the document lowering (LowerOptions::metaSlotOf); the playback link owns the objects.
struct Resources {
  std::span<const dsp::WavetableView* const> wavetables;
  std::span<const dsp::ShaperView* const> shapers;
  std::span<const dsp::SampleSlot* const> samples;  // SM.2: live sample slots (a missing one: a silent slot)
  std::span<const dsp::TuningTableView* const> tunings;  // T2.6
  std::span<const dsp::FrameTableSlot* const> frameTables;  // TMM.2
  std::span<VoiceTap* const> voiceTaps;                     // TMM.2
  std::span<TapRing* const> signalTaps;                     // TX.spectrum (signal_tap: analysis taps)
  std::span<const dsp::CurveSlot* const> curves;            // GU.1 (curve: a driven control's curve)
  // VP.4 (plugin: by its `slot`; missing: pass-through). VP.13a (review L3): atomics, the app's pool writes them.
  std::span<const std::atomic<PluginSlot*>> plugins;
};

struct InterpretOptions {
  uint32_t maxBlockFrames = 1024;  // largest ProcessContext::frames (buffers hold this many frames)
  uint32_t maxVoiceGroups = 8;     // voice groups with records and state (8 → 64 voices)
  const Resources* resources = nullptr;
  SleepMode sleep = SleepMode::On; // T1.x-silence (program_image.h)
};

// Not RT-safe (allocates and initialises the state arena). Errors: an op without a kernel for its lanes/Spl mask, an
// unknown engine source, a malformed solve block (unknown and equation counts differ), invalid options.
Result<std::unique_ptr<ProgramImage>> buildInterpreted(const graph::Schedule& schedule,
                                                       const InterpretOptions& options = {});

// T1b.x-perf (the T4.12-fix1 follow-up): a rough estimate of what an interpreted image of `schedule` costs per frame
// with `voiceGroups` occupied voice groups, in ns (ship build, this machine class): ≈ 1.1 ns per op and frame outside
// Control regions (a record per op, block-wise or per sample alike), plus ≈ 15 ns per solve-body op and Newton
// iteration (tangents, the update). Calibrated on bench/RESULTS.md's interpreter rows (EQ Eight, Auto Filter Clean /
// MS2, Operator full); within about 2× of them. Callers compare it with a budget (ProjectLink: keep a unit's JIT image
// instead of an interpreted one that would cost too much). Not RT-safe (it walks the schedule).
double estimateInterpretedNsPerFrame(const graph::Schedule& schedule, uint32_t voiceGroups) noexcept;

}  // namespace pq::engine
