#pragma once

// MO.1 (docs/plans/MO.md): the Math corpus — filters written in the Math language the user types (pq/document/
// math_expr.h, MX.16 / MX.23 programs), each with a C++ twin written the way a DSP engineer writes it (per-voice state
// struct, coefficients recomputed only when their inputs change, the same algorithm in float32). Shared by the bench
// (bench/math_corpus/bench_math_corpus.cpp: ns / frame per voice, Math interp + JIT vs twin, the gap table of
// bench/RESULTS.md "MO") and the correctness test (tests/jit/test_math_corpus.cpp: every program on both backends
// against its twin, every regime, 1 and 8 voices).
//
// How a program reaches the engine here: parseMathScript → per line mathExprCompile (the atoms the document lowering
// places for that line: modules.cpp mathLeafBlocks / mathEquationBlocks, a line's child modules flatten to the same
// atoms) → patch text, one binding per atom, lines wired by name, a line's own delayed name / y its feedback →
// graph::infer / optimise (48 kHz) / schedule → engine::buildInterpreted or jit::Compiler. Not through doc::lower: the
// letters' value blocks are params here (`param pC`), the panel's trace tap is not placed (Q?-MO.1-a).
//
// Inputs. A is the audio input (`in x`; with voices `x * voice.velocity`, so every voice is a voice-rate signal); the
// other letters are knobs (`param p<L>`), except in the Audio regime, where the program's MOVING letter (its cutoff,
// usually) is a second audio input. Regimes:
//   Const   every knob at rest (the engine's ramp-free code; the twin computes its coefficients once)
//   Moving  the moving letter's knob is written every block (the engine ramps what its Control region computes from it;
//           the twin recomputes its coefficients per block and ramps them as the engine does: 20 ms after a rest,
//           then from block to block, VS.47)
//   Audio   the moving letter is an audio-rate signal (the twin computes its coefficients every sample)

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "pq/engine/program_image.h"
#include "pq/graph/optimise.h"
#include "pq/graph/schedule.h"

namespace pq::mo {

inline constexpr double kRate = 48000.0;
inline constexpr uint32_t kBlock = 64;
inline constexpr uint32_t kRampFrames = 960;  // the engine's param ramp after a rest: 20 ms at 48 kHz (pq/graph/schedule.h)

enum class Regime : uint8_t { Const, Moving, Audio };
const char* regimeName(Regime r) noexcept;

struct Knob {
  char letter = 'C';
  double value = 0.0, lo = 0.0, hi = 1.0;
};

// A twin: runs blocks for `voices` voices (state per voice), coefficients from the knob values (by letter).
class Twin {
public:
  virtual ~Twin() = default;
  // x: the audio input; moving: the moving letter's value per frame (Audio) or null (its knob value in `knobs`).
  // out[v]: voice v's output. knobs[l]: letter 'A' + l's knob value this block.
  virtual void block(const float* x, const float* moving, const float* knobs, uint32_t frames, float* const* out) noexcept = 0;
};
using TwinFactory = std::unique_ptr<Twin> (*)(uint32_t voices, Regime regime, char movingLetter);

struct Program {
  std::string name;
  std::string text;          // the Math program
  std::vector<Knob> knobs;   // its letters but A
  char moving = 'C';         // the letter that moves (Moving, Audio)
  double depth = 0.5;        // the moving letter's swing: value · (1 + depth · sin)
  TwinFactory twin = nullptr;
  double tolerance = 1e-4;   // max |Math − twin| / max(1, peak |twin|), Const / Audio
  // the same, Moving: the engine ramps what its audio ops read (a program's intermediate values), the twin its own
  // coefficient set; while the knob moves the two glide along different (equivalent at rest) paths
  double moveTolerance = 1e-2;
};

const std::vector<Program>& corpus();

// The program as patch text. voice: A = x · voice.velocity and `out y : audio voice`.
std::string patchText(const Program& p, Regime r, bool voice);
// Parse + infer + optimise + schedule (exits with a message on failure: a corpus program must compile).
graph::Schedule scheduleOf(const std::string& patch, graph::OptimiseOptions oo = {});

// Feeds an image (or a twin) block by block with the corpus' signals: x a deterministic mix of sines and noise, the
// moving letter as above. voices 0: global (one output); else voice-rate, `voices` voices.
class Feed {
public:
  // cycle: the signals repeat after this many blocks (precomputed: run() only points at them and calls process()).
  Feed(const Program& p, Regime r, uint32_t voices, uint32_t cycle);
  // One block into `img`; lane 0 of the output (voice 0) appended to `out` when given.
  void run(engine::ProgramImage& img, std::vector<float>* out);
  void run(Twin& twin, std::vector<float>* out);
  void restart() { block_ = 0; }
  uint32_t voices() const noexcept { return voices_; }
  // The signals of block b (mod the cycle): x, the moving letter per frame (Audio), the knobs by letter.
  const float* x(uint64_t b) const noexcept { return &x_[(b % cycle_) * kBlock]; }
  const float* moving(uint64_t b) const noexcept { return &m_[(b % cycle_) * kBlock]; }
  const float* knobs(uint64_t b) const noexcept { return &knobs_[(b % cycle_) * 26]; }

private:
  void bind(const engine::ImageInterface& io);
  const Program& p_;
  Regime r_;
  uint32_t voices_, cycle_, groups_;
  uint64_t block_ = 0;
  std::vector<float> x_, m_, knobs_;      // per block: kBlock, kBlock, 26 floats
  std::vector<float> vin_;                // per block, per group: kBlock · 8 (lane v: x · (1 − 0.05 v))
  // image side
  const engine::ImageInterface* bound_ = nullptr;
  std::vector<float> params_;
  std::vector<int32_t> paramLetter_;  // per param slot: the letter
  std::vector<std::vector<float>> sig_, vout_, gout_;
  std::vector<const float*> inP_;
  std::vector<float*> outP_;
  std::vector<std::vector<const float*>> sigP_, vinP_;
  std::vector<std::vector<float*>> voutP_;
  std::vector<engine::VoiceGroupIO> gio_;
  engine::VoiceTable vt_;
  engine::ProcessContext ctx_;
  // twin side
  std::vector<std::vector<float>> tout_;
};

}  // namespace pq::mo
