#pragma once

// The format-neutral block a plugin processes (VP.3): planar float buffers and one sorted event list. One
// PluginInstance::process call per block; the Vst3 / Clap hosts translate this into ProcessData / clap_process
// without allocating (fixed-capacity event and parameter tables made at activate).

#include <cstdint>

namespace pq::plugins {

enum class NoteExpr : uint8_t {
  Tuning,      // semitones relative to the key (VST3 kTuningTypeID, CLAP_NOTE_EXPRESSION_TUNING)
  Volume,      // linear gain 0 … 4 (CLAP); VST3 normalised volume
  Pan,         // 0 left … 0.5 centre … 1 right
  Pressure,    // 0 … 1
  Brightness,  // 0 … 1
  Vibrato,     // 0 … 1
  Expression,  // 0 … 1
};

struct PluginEvent {
  enum class Kind : uint8_t {
    NoteOn,           // key, channel, noteId, value = velocity 0 … 1
    NoteOff,          // key, channel, noteId, value = release velocity
    NoteExpression,   // noteId (+ key, channel), expr, value (Tuning: semitones)
    ChannelBend,      // channel, value = −1 … 1 (the plugin's bend range, e.g. 48 st in MPE)
    ChannelPressure,  // channel, value 0 … 1
    Cc,               // channel, key = controller number, value 0 … 1
    Param,            // paramId, value normalised 0 … 1: a parameter point at `offset`
  };
  uint32_t offset = 0;  // frame in the block; events are sorted by offset
  Kind kind = Kind::NoteOn;
  NoteExpr expr = NoteExpr::Tuning;
  int16_t channel = 0;  // 0 … 15
  int16_t key = 0;      // 0 … 127 (or controller number for Cc)
  int32_t noteId = -1;  // −1 = none (match by key / channel)
  uint32_t paramId = 0;
  double value = 0;
};

struct TransportInfo {
  double tempo = 120;
  double ppqPos = 0;          // quarter notes
  int64_t samplePos = 0;      // SW.1: the song position in samples (0 at the song start; locate / loop move it)
  int64_t steadyPos = 0;      // SW.1: the engine's running sample count (VST3 continuousTimeSamples)
  bool playing = false;
  int32_t timeSigNum = 4;
  int32_t timeSigDen = 4;
  double barStartPpq = 0;     // SW.1: the last bar line at or before ppqPos
  bool loopActive = false;    // SW.1: the arrangement loop, in quarter notes
  double loopStartPpq = 0, loopEndPpq = 0;
  int64_t loopStartSample = 0, loopEndSample = 0;
};

// Buffers are planar, frames long; in and out may alias (in-place). Absent buses: count 0.
struct ProcessBlock {
  uint32_t frames = 0;
  const float* const* in = nullptr;
  uint32_t inChannels = 0;
  const float* const* sidechain = nullptr;
  uint32_t sidechainChannels = 0;
  float* const* out = nullptr;
  uint32_t outChannels = 0;
  const PluginEvent* events = nullptr;
  uint32_t eventCount = 0;
  TransportInfo transport;
};

enum class ProcessStatus : uint8_t {
  Ok,
  Sleep,         // CLAP_PROCESS_SLEEP: quiet with no input; may be skipped until input or events arrive
  Error,         // the plugin reported an error; outputs were cleared
  NotActive,     // not activated: outputs cleared
};

}  // namespace pq::plugins
