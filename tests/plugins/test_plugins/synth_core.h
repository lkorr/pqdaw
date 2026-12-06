#pragma once

// pq_test_synth's format-neutral core (VP.3): the log, the sine voices, the latency delay, the Win32 editor. The VST3
// and CLAP wrappers (synth_vst3.cpp, synth_clap.cpp) translate their events into SynthEvent and call process().

#include <atomic>
#include <cstdint>
#include <vector>

#include "../pq_test_plugin_api.h"

namespace pqtest {

void logEvent(const PqTestLogEntry& e);
void logTransport(const PqTestTransport& t);  // SW.1 (pq_test_plugin_transport)

enum ParamId : uint32_t { kGain = 1, kLatency = 2, kState = 3, kBendBase = 100 };
inline constexpr uint32_t kLatencySteps = 4096;
inline constexpr uint32_t kStateSteps = 1000;
inline constexpr double kBendRange = 48.0;

struct SynthEvent {
  enum Kind : uint8_t { NoteOn, NoteOff, Tuning, Bend, Pressure, Cc, Param, Expression };
  Kind kind = NoteOn;
  uint32_t offset = 0;
  int32_t key = -1, channel = -1, noteId = -1, expr = -1;
  uint32_t paramId = 0;
  double value = 0;
};

class SynthCore {
public:
  ~SynthCore();
  void activate(double sampleRate, uint32_t maxBlock);
  // Events sorted by offset (stable). out: nch channels of frames.
  void process(const SynthEvent* ev, uint32_t n, float* const* out, uint32_t nch, uint32_t frames);
  void setParam(uint32_t id, double v);  // gain / latency (state is read-only)
  double param(uint32_t id) const;
  uint32_t latencyFrames() const { return latency_.load(); }
  uint64_t counter() const { return counter_.load(); }
  void setCounter(uint64_t c) { counter_.store(c); }
  uint64_t blocks() const { return block_; }

private:
  struct Voice {
    bool on = false;
    int32_t key = 0, channel = 0, noteId = -1;
    double velocity = 0, tuning = 0, phase = 0;
  };
  void apply(const SynthEvent& e);
  double freq(const Voice& v) const;

  double sr_ = 48000;
  std::atomic<double> gain_{0.5};
  std::atomic<uint32_t> latency_{0};
  std::atomic<uint64_t> counter_{0};
  uint64_t block_ = 0;
  Voice voices_[16];
  double bend_[16] = {};
  std::vector<float> delay_;  // kLatencySteps + 1 frames
  uint32_t delayPos_ = 0;
};

// VP.13a: the test modes (pq_test_plugin_set_mode, pq_test_plugin_api.h kPqMode*).
uint32_t mode();

// VP.6b: like Serum 2 / Lucid / LHI st1b, the synth needs an OLE single-threaded apartment on the thread that
// initialises it (initialize / init refuse otherwise; a real plugin crashes there).
bool onOleSta();
// VP.6b: like Lucid's createView, making the editor (VST3 createView, CLAP gui.create) uses 3 MB of stack: a host whose
// main thread has the default 1 MB overflows there.
void useEditorStack();
inline constexpr size_t kEditorStackBytes = size_t(3) << 20;

// The editor: a child window of `parent`, w × h client size.
void* createEditor(void* parent, int w, int h);
void destroyEditor(void* hwnd);
void resizeEditor(void* hwnd, int w, int h);
// PB.6: the host is setting the editor's size: kPqModeBlockEditor blocks, kPqModeCrashEditor crashes.
void misbehaveOnSize();
inline constexpr int kEditorW = 400, kEditorH = 300, kEditorMinW = 200, kEditorMinH = 150;

}  // namespace pqtest
