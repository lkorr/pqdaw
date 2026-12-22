#pragma once

// JF.1 (docs/plans/NT.md "JF.1"): the meta-of-Math corpus — meta modules (a group) built ONLY from Math modules and
// cables, each re-implementing a stock block with the same algorithm, against that stock block, through the real
// playback path (doc ops → doc::lower → app::ProjectLink → engine, JIT images). Shared by the bench
// (bench_meta_math.cpp: ns / frame, the gap table of bench/RESULTS.md "JF.1") and the correctness test
// (tests/app/test_meta_math_corpus.cpp: every pair's two outputs within the pair's stated tolerance).
//
// The rig: one MIDI track, the default instrument (Basic Synth: Phase Accumulator → Wavetable → Envelope) holding
// `voices` notes; the block under test goes INSIDE the instrument group between its Envelope and its Out, so it runs
// per voice (the JIT's voice lanes). Side::None leaves the Envelope → Out cable: its cost is the baseline taken off.
//   Side::Meta   a plain group (the "meta module") holding the pair's Math modules (addDevice module:math,
//                setMathEquation, setDeviceGroup), its In → the modules, a module → its Out; the knobs cabled into the
//                modules' letter jacks
//   Side::Stock  the stock blocks the stock module lowers to (an atom block per kernel: svf, follow, gain, delay_fade …,
//                wired as the stock module's builder wires them, modules.cpp), the same knobs cabled into them
// Knobs are value blocks on the track (global, param rate). Regimes (the pair's MOVING knob):
//   Const   at rest
//   Moving  written every block (the engine's 20 ms param ramps run)
//   Audio   replaced by `v + d · sin(2π · 3 Hz · t)`, d = half the distance from v to the nearer end of [lo, hi] (a
//           sine_hz atom → muladd: the same on both sides)

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "pq/app/project_link.h"
#include "pq/document/edit_core.h"
#include "pq/document/store.h"

namespace pq::jf {

inline constexpr double kRate = 48000.0;
inline constexpr uint32_t kBlock = 64;

enum class Regime : uint8_t { Const, Moving, Audio };
enum class Side : uint8_t { None, Stock, Meta };
const char* regimeName(Regime r) noexcept;
const char* sideName(Side s) noexcept;

// A signal: a device's output port.
struct Sig {
  doc::DeviceId dev;
  std::string port;
};

class Rig;

// What a pair's builders see.
class Build {
public:
  explicit Build(Rig& r) : rig_(r) {}
  Sig x;  // the signal into the block (the voice)
  // The pair's moving knob (Const / Moving: a value block over [lo, hi] at v; Audio: v + d · sine, inside [lo, hi]).
  Sig moving(double lo, double hi, double v);
  Sig knob(double lo, double hi, double v);  // a knob at rest
  // Meta: a Math module in the meta group; its letter jacks (A: its main input).
  doc::DeviceId math(const std::string& text);
  void into(const Sig& from, doc::DeviceId math, char letter);
  // Stock: an atom block in the instrument group; wire into one of its inputs; a setting.
  doc::DeviceId atom(const std::string& name);
  void wire(const Sig& from, doc::DeviceId to, const std::string& param);
  void setting(doc::DeviceId d, const std::string& name, double v);
  Sig out;  // what the builder sets: the block's output

private:
  Rig& rig_;
};

struct Pair {
  std::string name;
  std::string what;                 // the stock side, as the table names it
  double tolerance = 1e-4;          // max |meta − stock| / max(1e-3, peak |stock|) after the swap to JIT
  double moveTolerance = 1e-2;      // the same while the knob moves (the ramps glide along different paths)
  std::vector<Regime> regimes;
  uint32_t modules = 0;             // Math modules on the meta side (filled by the builder)
  void (*meta)(Build&) = nullptr;
  void (*stock)(Build&) = nullptr;
};
const std::vector<Pair>& corpus();

// The JIT backend the rigs' links use (fn null: the default, compile::jitUnitBackend). The bench's PQ_BENCH_DUMP.
void setBackend(const engine::UnitBackend& b);

class Rig {
public:
  // Builds the project and the link (compileThread off: compiles run in flush()). jit false: interpreter only.
  Rig(const Pair& p, Side s, Regime r, uint32_t voices, bool jit = true);
  ~Rig();
  Rig(const Rig&) = delete;
  Rig& operator=(const Rig&) = delete;
  // One block (the moving knob written first in Moving); the left channel in left().
  void run() {
    move();
    process();
  }
  void move();     // Moving: the knob's next position (a document edit: the UI's side, not timed by the bench)
  void process();  // one block of audio
  // Whether every JIT image wanted has been published (or failed: jitErrors()).
  bool jitReady();
  uint32_t jitErrors();
  const std::vector<float>& left() const noexcept { return l_; }
  uint32_t modules() const noexcept { return modules_; }
  doc::Project const& doc() const { return *store_.current(); }
private:
  friend class Build;
  doc::DeviceId add(std::string patch);
  doc::DeviceId intoGroup(doc::DeviceId d, doc::DeviceId g);
  void edit(const doc::ops::EditResult& e);
  void connect(const Sig& from, doc::DeviceId to, const std::string& param);

  doc::DocumentStore store_;
  doc::ListenerId sub_{};
  std::unique_ptr<app::ProjectLink> link_;
  doc::TrackId track_;
  doc::DeviceId inst_, meta_;
  doc::DeviceId movingKnob_;
  double moveLo_ = 0.0, moveHi_ = 1.0, moveV_ = 0.0;
  Regime regime_;
  uint32_t moves_ = 0, modules_ = 0;
  std::vector<float> l_ = std::vector<float>(kBlock), r_ = std::vector<float>(kBlock);
  int64_t time_ = 0;
};

}  // namespace pq::jf
