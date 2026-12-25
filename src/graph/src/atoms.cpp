#include "pq/graph/atoms.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdlib>

#include "pq/dsp/atom_state.h"
#include "latency_rules.h"
#include "response_rules.h"

namespace pq::graph {

namespace {

using namespace atom_flags;

// Declared port types used by the table. Infer fields are decided by T1.3 (math follows its inputs).
constexpr PortType kR = portType(Kind::Real);
constexpr PortType kB = portType(Kind::Bool);
constexpr PortType kAny = portType(Kind::Infer);
constexpr PortType kRConst = portType(Kind::Real, Rate::Const, Poly::Global, kWidthMono);  // structural, e.g. max delay
constexpr PortType kRAudio = portType(Kind::Real, Rate::Audio);
constexpr PortType kBAudio = portType(Kind::Bool, Rate::Audio);
constexpr PortType kRMonoOut = portType(Kind::Infer, Rate::Infer, Poly::Infer, kWidthMono);
constexpr PortType kVoiceRA = portType(Kind::Real, Rate::Audio, Poly::Voice, kWidthMono);
constexpr PortType kVoiceRP = portType(Kind::Real, Rate::Param, Poly::Voice, kWidthMono);
constexpr PortType kVoiceBA = portType(Kind::Bool, Rate::Audio, Poly::Voice, kWidthMono);
constexpr PortType kGlobalRA = portType(Kind::Real, Rate::Audio, Poly::Global, kWidthMono);
constexpr PortType kGlobalRP = portType(Kind::Real, Rate::Param, Poly::Global, kWidthMono);
constexpr PortType kGlobalBP = portType(Kind::Bool, Rate::Param, Poly::Global, kWidthMono);
constexpr PortType kGlobalRC = portType(Kind::Real, Rate::Const, Poly::Global, kWidthMono);
constexpr PortType kGlobalAudioN = portType(Kind::Real, Rate::Audio, Poly::Global, kWidthInfer);
constexpr PortType kRParamBound = portType(Kind::Real, Rate::Param);  // read once per block by the kernel
constexpr PortType kGlobalAny = portType(Kind::Infer, Rate::Infer, Poly::Global);

// Reference pitch default (SPEC §15: C3 = 261.626 Hz), used by cents_to_hz / hz_to_cents when `ref` is unconnected.
constexpr float kRefHz = 261.626f;

// ---- port lists -------------------------------------------------------------------------------------------------
constexpr PortSpec pOutR[] = {{"out", kR}};
constexpr PortSpec pOutB[] = {{"out", kB}};
constexpr PortSpec pOutAny[] = {{"out", kAny}};
constexpr PortSpec pOutRAudio[] = {{"out", kRAudio}};
constexpr PortSpec pOutBAudio[] = {{"out", kBAudio}};
constexpr PortSpec pQ[] = {{"q", kBAudio}};

constexpr PortSpec pX[] = {{"x", kR}};
constexpr PortSpec pAB[] = {{"a", kR}, {"b", kR}};
constexpr PortSpec pYX[] = {{"y", kR}, {"x", kR}};  // MX.2: atan2
constexpr PortSpec pAnyAB[] = {{"a", kAny}, {"b", kAny}};
constexpr PortSpec pBoolX[] = {{"x", kB}};
constexpr PortSpec pBoolAB[] = {{"a", kB}, {"b", kB}};

constexpr PortSpec pPhasor[] = {{"hz", kR, false, 0.0f, true}, {"reset", kB, true, 0.0f}};
constexpr PortSpec pSine[] = {{"phase", kR}};
// The kernel picks the mipmap from the phase increment (T1.6), so wavetable has no `hz` input.
constexpr PortSpec pWavetable[] = {{"phase", kR}, {"table", kRConst, true, 0.0f}};
constexpr PortSpec pNoise[] = {{"seed", kRConst, true, 0.0f}};
// NZ.1 (pq/dsp/atoms.h "Generators"): the noise module's stepped random source. rate in Hz (≥ sr, the default: every
// frame), trig / reset rising edges, a sync grid of `grid` beats on `beat`, smooth 0 … 1, colour dB/oct, density Hz (the
// default: continuous), steps (0: off), seed; dist 0 uniform / 1 gaussian and lanes 1 seeded apart / 0 one stream (consts).
constexpr PortSpec pNoiseStep[] = {{"rate", kR, true, 1.0e9f},    {"trig", kB, true, 0.0f},
                                   {"beat", kR, true, 0.0f},      {"grid", kR, true, 0.0f},
                                   {"reset", kB, true, 0.0f},     {"smooth", kR, true, 0.0f},
                                   {"colour", kR, true, 0.0f},    {"density", kR, true, 100000.0f},
                                   {"steps", kR, true, 0.0f},     {"seed", kR, true, 0.0f},
                                   {"dist", kRConst, true, 0.0f}, {"lanes", kRConst, true, 1.0f}};
// TMM.2: a live frame table (the slot `table`, a resource id the link owns) read at a frame position in [0, 1];
// voice_tap samples x into the voice tap `slot` for a meta module's face (a sink: no outputs).
constexpr PortSpec pWavetablePos[] = {{"phase", kR}, {"position", kR, true, 0.0f}, {"table", kRConst, true, 0.0f}};
constexpr PortSpec pVoiceTap[] = {{"x", kR}, {"slot", kRConst, true, 0.0f}};
// TX.spectrum: signal_tap copies a device's input (inL, inR) and output (outL, outR) into the analysis tap `slot`.
constexpr PortSpec pSignalTap[] = {{"inL", kGlobalRA},  {"inR", kGlobalRA, true, 0.0f}, {"outL", kGlobalRA, true, 0.0f},
                                   {"outR", kGlobalRA, true, 0.0f}, {"slot", kRConst, true, 0.0f}};
// MX.7a: trace_tap copies its signals (x repeats: ≥ 1, ≤ dsp::kTraceTapMaxChannels) into the analysis tap `slot`, one
// ring channel per signal, sample-aligned.
constexpr PortSpec pTraceTap[] = {{"slot", kRConst, true, 0.0f}, {"x", kGlobalRA}};
// TMM.8 (pq/dsp/wave_live.h): the Wavetable's live warp / fold / sync read (mode: 0 Bend, 1 Mirror, 2 Pulse width;
// corr 1: band-limited corrections of its jumps and kinks, output delayed 4 samples) and Shape mode's ADAA read.
constexpr PortSpec pWavetableLive[] = {{"phase", kR},
                                       {"position", kR, true, 0.0f},
                                       {"warp", kR, true, 0.0f},
                                       {"fold", kR, true, 0.0f},
                                       {"sync", kR, true, 0.0f},
                                       {"pd", kR, true, 0.0f},  // WT.3: phase distortion, drive, bias
                                       {"drive", kR, true, 0.0f},
                                       {"bias", kR, true, 0.0f},
                                       {"table", kRConst, true, 0.0f},
                                       {"mode", kRConst, true, 0.0f},
                                       {"corr", kRConst, true, 0.0f}};
constexpr PortSpec pWavetableShape[] = {{"x", kR}, {"position", kR, true, 0.0f}, {"table", kRConst, true, 0.0f}};

constexpr PortSpec pClip[] = {{"x", kR}, {"lo", kR}, {"hi", kR}};
constexpr PortSpec pLerp[] = {{"a", kR}, {"b", kR}, {"t", kR}};
constexpr PortSpec pSelect[] = {{"cond", kB}, {"a", kAny}, {"b", kAny}};
constexpr PortSpec pCentsToHz[] = {{"cents", kR}, {"ref", kR, true, kRefHz}};
constexpr PortSpec pHzToCents[] = {{"hz", kR}, {"ref", kR, true, kRefHz}};
constexpr PortSpec pDb[] = {{"db", kR}};
constexpr PortSpec pGain[] = {{"gain", kR}};
constexpr PortSpec pGate[] = {{"gate", kB}};

constexpr PortSpec pSchmitt[] = {{"x", kR}, {"lo", kR}, {"hi", kR}};
constexpr PortSpec pSrff[] = {{"set", kB}, {"reset", kB}};
constexpr PortSpec pDff[] = {{"d", kB}, {"clk", kB}};
constexpr PortSpec pTff[] = {{"t", kB}, {"clk", kB}};
constexpr PortSpec pCounter[] = {
    {"up", kB}, {"down", kB, true, 0.0f}, {"reset", kB, true, 0.0f}, {"wrap", kRConst, true, 0.0f}};
constexpr PortSpec pClockdiv[] = {{"clk", kB}, {"div", kR}};
constexpr PortSpec pMux[] = {{"index", kR}, {"in", kAny}};
constexpr PortSpec pDemuxIn[] = {{"index", kR}, {"x", kAny}};
constexpr PortSpec pTimer[] = {{"trig", kB}, {"dur", kR}};
constexpr PortSpec pPulse[] = {{"period", kR, true, 0.0f}};

constexpr PortSpec pZ1[] = {{"x", kAny, false, 0.0f, true}, {"init", kRConst, true, 0.0f}};
constexpr PortSpec pDelay[] = {{"x", kR, false, 0.0f, true}, {"time", kR}, {"max", kRConst}};
// DT.2: delay_fade's `fade` (seconds, param rate: read once per block) after the delay line's three; DT.4: `crossfade`
// (param rate; 0 = Repitch: every change glides the head, ≥ 0.5 = DT.2's glide-or-crossfade).
constexpr PortSpec pDelayFade[] = {{"x", kR, false, 0.0f, true}, {"time", kR}, {"max", kRConst}, {"fade", kRParamBound, true, 0.03f},
                                   {"crossfade", kRParamBound, true, 0.0f}};
// T6.2: a pure delay of `frames` samples (at the node's rate) that REPORTS its latency (plugin-delay compensation).
// DY.1: plus `time` seconds, whole samples: total = frames + round(time · sr) (optimise() folds it into frames).
constexpr PortSpec pLatency[] = {{"x", kR, false, 0.0f, true}, {"frames", kRConst}, {"time", kRConst, true, 0.0f}};
// MX.5: x as it is, REPORTING frames + round(time · sr) of latency (a lookahead's lead: the value is early by that much
// for what meets it, so the compensation delays the rest; pq/graph/latency.h). No kernel: the scheduler aliases x.
constexpr PortSpec pLead[] = {{"x", kR}, {"frames", kRConst, true, 0.0f}, {"time", kRConst, true, 0.0f}};
// DY.1 (pq/dsp/atoms.h "Dynamics"): follow's time constants in seconds (any rate; param rate: once per block);
// window's length (seconds, const: it sizes the state) and op (0 max, 1 min, 2 mean).
constexpr PortSpec pFollow[] = {{"x", kR}, {"attack", kR, true, 0.001f}, {"release", kR, true, 0.1f}};
constexpr PortSpec pWindow[] = {{"x", kR}, {"time", kRConst}, {"op", kRConst, true, 0.0f}};
// DY.5: the BS.1770 true-peak estimate of x (a group delay of 6 frames it does not report).
constexpr PortSpec pTruePeak[] = {{"x", kR}};
// VS.11: band_dynamics (pq/dsp/band_dynamics.h): two signals of which the louder counts, lane by lane, per voice or global; mode
// the svf's (structural), the times in seconds, the rest any rate (read every 8 frames).
constexpr PortSpec pBandDynamics[] = {{"x", kRAudio},
                                      {"xr", kRAudio},
                                      {"cutoff", kR},
                                      {"q", kR, true, 0.70710678f},
                                      {"gain", kR, true, 1.0f},
                                      {"threshold", kR, true, -24.0f},
                                      {"ratio", kR, true, 4.0f},
                                      {"attack", kR, true, 0.01f},
                                      {"release", kR, true, 0.1f},
                                      {"mode", kRConst, true, 4.0f}};
constexpr PortSpec pSampleHold[] = {{"x", kR}, {"trig", kB}};
constexpr PortSpec pLatch[] = {{"x", kAny}, {"enable", kB}};

constexpr PortSpec pShaper[] = {{"x", kR}, {"table", kRConst, true, 0.0f}};
// GU.1: a control's curve; `convert` 0 leaves out its output conversion (dB → gain), `slot` its CurveSlot.
constexpr PortSpec pCurve[] = {{"x", kR}, {"convert", kRConst, true, 1.0f}, {"slot", kRConst, true, 0.0f}};
constexpr PortSpec pChannel[] = {{"x", kAny}, {"index", kRConst}};
constexpr PortSpec pChannelOut[] = {{"out", kRMonoOut}};
constexpr PortSpec pPack[] = {{"in", kAny}};

constexpr PortSpec pVoiceRA[] = {{"out", kVoiceRA}};
constexpr PortSpec pVoiceRP[] = {{"out", kVoiceRP}};
constexpr PortSpec pVoiceBA[] = {{"out", kVoiceBA}};
constexpr PortSpec pGlobalRA[] = {{"out", kGlobalRA}};
constexpr PortSpec pGlobalRP[] = {{"out", kGlobalRP}};
constexpr PortSpec pGlobalBP[] = {{"out", kGlobalBP}};
constexpr PortSpec pGlobalRC[] = {{"out", kGlobalRC}};
constexpr PortSpec pGlobalAudioN[] = {{"out", kGlobalAudioN}};

// Sample playback (T1.6 kernels; SM.2: every one reads a live sample slot, pq/dsp/sample_slot.h): `sample` names the
// slot (a resource). sample_read_*: 32.32 fixed-point playhead that advances by `rate` (× the file's rate / the
// engine's: 1 plays at the file's speed) per sample (so `rate` is a delayed input); everything after `reset` is read
// once per block (param-rate bound). units 0: positions in frames; 1: in [0, 1] of the sample, fades in seconds.
constexpr PortSpec pSampleRead[] = {{"sample", kRConst},
                                    {"rate", kR, false, 0.0f, true},
                                    {"reset", kB, true, 0.0f},
                                    {"start", kRParamBound, true, 0.0f},
                                    {"loopStart", kRParamBound, true, 0.0f},
                                    {"loopEnd", kRParamBound, true, 0.0f},
                                    {"fade", kRParamBound, true, 0.0f},
                                    {"pingpong", kRParamBound, true, 0.0f},
                                    {"end", kRParamBound, true, 1.0e30f},
                                    {"fadeIn", kRParamBound, true, 0.0f},
                                    {"fadeOut", kRParamBound, true, 0.0f},
                                    {"units", kRConst, true, 0.0f},
                                    // SM.15 (Re-Pitch): tempo > 0 (BPM): the rate × the local speed of the sample's
                                    // warp law at the playhead (no markers: tempo / sampleBpm).
                                    {"tempo", kRParamBound, true, 0.0f},
                                    {"sampleBpm", kRParamBound, true, 120.0f}};
constexpr PortSpec pSampleReadOut[] = {{"out", kRAudio}, {"playing", kBAudio}, {"right", kRAudio}, {"pos", kRAudio}};
constexpr PortSpec pSampleSlice[] = {{"sample", kRConst}, {"key", kR}, {"units", kRConst, true, 0.0f}};
constexpr PortSpec pSampleSliceOut[] = {{"start", kR}, {"end", kR}};
constexpr PortSpec pSampleScrub[] = {{"sample", kRConst}, {"pos", kR}};
constexpr PortSpec pSampleScrubOut[] = {{"out", kRAudio}, {"right", kRAudio}};
constexpr PortSpec pSamplePos[] = {{"sample", kRConst}, {"pos", kR}};
// SM.4: sampler_warp (pq/dsp/atoms.h): a Beats / Tones / Texture voice per lane; rate per sample, the rest per block.
constexpr PortSpec pSamplerWarp[] = {{"sample", kRConst},  // (rate is read at its own sample: not delayed)
                                     {"rate", kR},
                                     {"reset", kB, true, 0.0f},
                                     {"start", kRParamBound, true, 0.0f},
                                     {"end", kRParamBound, true, 1.0f},
                                     {"loopStart", kRParamBound, true, 0.0f},
                                     {"loopEnd", kRParamBound, true, 0.0f},
                                     {"bpm", kRParamBound, true, 120.0f},
                                     {"sampleBpm", kRParamBound, true, 120.0f},
                                     {"mode", kRConst, true, 3.0f},  // dsp::AudioWarp (3: Tones)
                                     {"grain", kRParamBound, true, 0.03f},
                                     {"flux", kRParamBound, true, 0.0f},
                                     {"sliceLoop", kRConst, true, 1.0f},
                                     {"envelope", kRParamBound, true, 100.0f},
                                     {"sr", kRParamBound, true, 48000.0f},
                                     {"formants", kRParamBound, true, 100.0f},  // SM.5: Complex Pro
                                     {"formantOrder", kRParamBound, true, 128.0f}};
// SM.6: granular (pq/dsp/atoms.h): grains per lane; hz and reset per sample, the rest per block.
constexpr PortSpec pGranular[] = {{"sample", kRConst},
                                  {"hz", kR},
                                  {"reset", kB, true, 0.0f},
                                  {"root", kRParamBound, true, 261.63f},
                                  {"ratio", kRParamBound, true, 1.0f},
                                  {"start", kRParamBound, true, 0.0f},
                                  {"end", kRParamBound, true, 1.0f},
                                  {"position", kRParamBound, true, 0.0f},
                                  {"scan", kRParamBound, true, 1.0f},
                                  {"size", kRParamBound, true, 0.08f},
                                  {"density", kRParamBound, true, 30.0f},
                                  {"sprayTime", kRParamBound, true, 0.0f},
                                  {"sprayPitch", kRParamBound, true, 0.0f},
                                  {"sprayPan", kRParamBound, true, 0.0f},
                                  {"freeze", kRParamBound, true, 0.0f},
                                  {"shape", kRConst, true, 0.0f},
                                  {"mode", kRConst, true, 1.0f},
                                  {"grains", kRConst, true, 16.0f},
                                  {"harmonic", kRConst, true, 0.0f},
                                  {"sr", kRParamBound, true, 48000.0f}};
// CV.1: convolve (pq/dsp/atoms.h "Tables"): a stereo effect, global audio only (its engine is the slot's).
// BR.AA: pos, the engine's family position (pq/dsp/convolve.h "Families"; unwired 0: a plain engine's only entry).
constexpr PortSpec pConvolve[] = {{"sample", kRConst}, {"x", kGlobalRA}, {"right", kGlobalRA}, {"pos", kGlobalRA, true, 0.0f}};
constexpr PortSpec pConvolveOut[] = {{"out", kGlobalRA}, {"right", kGlobalRA}};
// SI.1: widen (pq/dsp/atoms.h "Stereo"): a stereo effect, global audio only.
constexpr PortSpec pWiden[] = {{"x", kGlobalRA}, {"xr", kGlobalRA}, {"g", kGlobalRA}};
// SI.7: side_band (pq/dsp/atoms.h "Stereo"): a stereo effect, global audio only; the frequencies any rate, unwired off.
constexpr PortSpec pSideBand[] = {{"x", kGlobalRA}, {"xr", kGlobalRA}, {"lo", kR, true, 20.0f}, {"hi", kR, true, 20000.0f}};
// TD.1: transient (pq/dsp/atoms.h "Stereo"): a stereo detector, global audio in; the amount (audio) and the bang (a
// one-sample Bool); threshold, retrigger (seconds), focus (Hz) read once per block.
constexpr PortSpec pTransient[] = {{"x", kGlobalRA},
                                   {"xr", kGlobalRA},
                                   {"threshold", kRParamBound, true, 0.5f},
                                   {"retrigger", kRParamBound, true, 0.03f},
                                   {"focus", kRParamBound, true, 1000.0f}};
constexpr PortSpec pTransientOut[] = {{"out", kGlobalRA}, {"bang", portType(Kind::Bool, Rate::Audio, Poly::Global, kWidthMono)}};
// MB.1: crossover (pq/dsp/atoms.h "Stereo"): a stereo pair in, five stereo pairs out (those past `bands` silent);
// bands and slope structural, the frequencies any rate (smoothed params, or audio-rate modulation).
constexpr PortSpec pCrossover[] = {{"x", kGlobalRA},          {"xr", kGlobalRA},          {"bands", kRConst, true, 3.0f},
                                   {"slope", kRConst, true, 24.0f}, {"f1", kR, true, 100.0f},    {"f2", kR, true, 400.0f},
                                   {"f3", kR, true, 1500.0f},      {"f4", kR, true, 5000.0f}};
constexpr PortSpec pCrossoverOut[] = {{"b1", kGlobalRA}, {"b1r", kGlobalRA}, {"b2", kGlobalRA}, {"b2r", kGlobalRA},
                                      {"b3", kGlobalRA}, {"b3r", kGlobalRA}, {"b4", kGlobalRA}, {"b4r", kGlobalRA},
                                      {"b5", kGlobalRA}, {"b5r", kGlobalRA}};
// MC.1: level_gain (pq/dsp/atoms.h "Dynamics", pq/dsp/level_gain.h): a stereo pair in and out, one level for both; detector
// structural, the times in seconds, the rest any rate (read every 8 frames).
constexpr PortSpec pLevelGain[] = {{"x", kGlobalRA},
                                   {"xr", kGlobalRA},
                                   {"input", kR, true, 1.0f},
                                   {"above", kR, true, 0.0f},
                                   {"aboveSlope", kR, true, 0.0f},
                                   {"below", kR, true, -80.0f},
                                   {"belowSlope", kR, true, 0.0f},
                                   {"attack", kR, true, 0.01f},
                                   {"release", kR, true, 0.1f},
                                   {"amount", kR, true, 1.0f},
                                   {"knee", kR, true, 6.0f},
                                   {"detector", kRConst, true, 1.0f}};
constexpr PortSpec pLevelGainOut[] = {{"out", kGlobalRA}, {"right", kGlobalRA}, {"level", kGlobalRA}, {"change", kGlobalRA}};
constexpr PortSpec pReduce[] = {{"x", kAny}};
constexpr PortSpec pReduceOut[] = {{"out", kGlobalAny}};
constexpr PortSpec pMulAdd[] = {{"a", kR}, {"b", kR}, {"c", kR}};
constexpr PortSpec pSend[] = {{"x", kR}, {"bus", kRConst}};
constexpr PortSpec pClipPlayer[] = {{"clip", kRConst}};
constexpr PortSpec pTrackInput[] = {{"slot", kRConst}};
// VP.4 (docs/plans/VP.md D3 "Graph"; ARCHITECTURE "Plugin hosting"): a hosted plugin. `slot` is the plugin slot the
// engine calls (Resources::plugins), `latency` the frames it reports (PDC), `in` / `sc` its main and sidechain input
// (up to stereo), then its exposed params as triples (id >> 16, id & 0xFFFF, value): the ids are consts, the value is
// read once per block (block-rate, a param point at offset 0 when it changed).
constexpr PortSpec pPlugin[] = {{"slot", kRConst},
                                {"latency", kRConst, true, 0.0f},
                                {"in", kGlobalAudioN, true, 0.0f},
                                {"sc", kGlobalAudioN, true, 0.0f},
                                {"p", kR, true, 0.0f}};
constexpr PortSpec pPluginOut[] = {{"out", kGlobalAudioN}};
// Tuning as a signal (T2.6, SPEC §3.3; pq/dsp/tuning_table.h). `table` names the tuning table resource.
constexpr PortSpec pTuningHz[] = {{"degree", kR},
                                  {"equave", kR, true, 0.0f},
                                  {"hz", kR},
                                  {"cents", kR, true, 0.0f},
                                  {"generator", kR, true, 0.0f},
                                  {"period", kR, true, 1200.0f},
                                  {"stretch", kR, true, 0.0f},
                                  {"reference", kR, true, kRefHz},
                                  {"table", kRConst, true, 0.0f},
                                  {"select", kR, true, 0.0f},   // T2.6-fix3: voice.tuning (which node a voice follows)
                                  {"node", kR, true, 0.0f}};    // this node's number (0: every voice with a degree)
constexpr PortSpec pTuningHzOut[] = {{"hz", kR}, {"cents", kR}};
constexpr PortSpec pTuneVoices[] = {{"hz", kR}, {"cents", kR, true, 0.0f}};
// T3.17-fix2: smoothed gains (time in seconds, 2 ms by default; the compiler converts it to samples). T4.x-fix-dsp:
// `start` 1 = the first block starts at the target (0, the default: fade in from 0).
constexpr PortSpec pGainIn[] = {{"x", kR}, {"g", kR}, {"time", kRConst, true, 0.002f}, {"start", kRConst, true, 0.0f}};
// EQ.1 (pq/dsp/svf_design.h): the svf cascade. gain is a linear amplitude (a dB literal is one); mode 0..7 = lowpass,
// highpass, bandpass, notch, bell, lowshelf, highshelf, allpass; stages 1..64 (bell, notch: 1); prewarp 0 matched,
// 1 bilinear.
constexpr PortSpec pSvf[] = {{"x", kR},
                             {"cutoff", kR, true, 1000.0f},
                             {"q", kR, true, 0.70710678f},
                             {"gain", kR, true, 1.0f},
                             {"mode", kRConst, true, 0.0f},
                             {"stages", kRConst, true, 1.0f},
                             {"prewarp", kRConst, true, 0.0f}};
constexpr PortSpec pGainAddIn[] = {{"acc", kR}, {"x", kR}, {"g", kR}, {"time", kRConst, true, 0.002f},
                                   {"start", kRConst, true, 0.0f}};

// TMM.6: the oversample region's rate converters, inserted by infer() on every audio-rate wire that crosses a region's
// boundary (pq/dsp/oversample.h). `factor` is the region's n (a const the compiler writes).
constexpr PortSpec pOversampleR[] = {{"x", kR}, {"factor", kRConst}};
constexpr PortSpec pOversampleB[] = {{"x", kB}, {"factor", kRConst}};

constexpr std::span<const PortSpec> kNoPorts{};

// ---- signatures -------------------------------------------------------------------------------------------------
constexpr uint32_t kMath = kBroadcast;
constexpr uint32_t kMathC = kBroadcast | kCommutative;
constexpr uint32_t kFast = kBroadcast | kFastApprox;

using C = AtomCategory;

// State block sizes are the dsp kernels' (T1.6): one block per node per channel, holding 8 voice lanes (a voice
// group) or one global instance in lane 0. Delay lines add their ring (kVariableState).
constexpr uint32_t kPhasorState = sizeof(dsp::PhasorState);
constexpr uint32_t kEdgeState = sizeof(dsp::EdgeState);
constexpr uint32_t kFlipFlopState = sizeof(dsp::FlipFlopState);
constexpr uint32_t kDelayState = sizeof(dsp::DelayState);

// Order is free (lookup goes through the sorted name index); grouped as in SPEC §7.2.
const AtomSignature kAtoms[] = {
    // Generators. phasor keeps a uint32 fixed-point phase (CLAUDE.md §3); its output is the phase before the
    // increment, so `hz` only affects the next sample (delayed) while `reset` acts immediately.
    {"phasor", C::Generator, pPhasor, pOutRAudio, kPhasorState, kStateful, 0, {}, "phase 0..1 at hz; reset (sync) restarts at 0"},
    {"sine", C::Generator, pSine, pOutR, 0, kMath, 0, {}, "sin(2π·phase) of a 0..1 phase"},
    {"sine_hz", C::Generator, pPhasor, pOutRAudio, kPhasorState, kStateful, 0, {}, "sine oscillator at hz (= sine(phasor(hz)))"},
    {"wavetable", C::Generator, pWavetable, pOutR, sizeof(dsp::WavetableState), kStateful | kBroadcast, 0, {},
     "band-limited table read by phase; mipmap chosen from the phase increment"},
    {"wavetable_pos", C::Generator, pWavetablePos, pOutR, sizeof(dsp::WavetablePosState), kStateful | kBroadcast, 0, {},
     "live frame table read by phase at a frame position 0..1; swaps crossfade over 64 samples"},
    {"wavetable_live", C::Generator, pWavetableLive, pOutR, sizeof(dsp::WavetableLiveState), kStateful | kBroadcast, 0,
     {}, "live frame table read through sync, warp (mode), phase distortion, then bias / fold / drive per sample; for an "
         "oversample region", nullptr, 0, latency_rules::waveLive},
    {"wavetable_shape", C::Shaping, pWavetableShape, pOutR, sizeof(dsp::WavetableShapeState), kStateful | kBroadcast, 0,
     {}, "live frame table as a transfer curve of x in -1..1 (clamped), antiderivative anti-aliased"},
    {"noise", C::Generator, pNoise, pOutRAudio, sizeof(dsp::NoiseState), kStateful, 0, {}, "white noise in −1..1 (uint32 generator state)"},
    {"noise_step", C::Generator, pNoiseStep, pOutRAudio, sizeof(dsp::NoiseStepState), kStateful, 0, {},
     "a random value per step (rate, trig, sync grid), coloured, folded, sparse, quantised, glided: the Noise module"},

    // Math (exact). Operators: + − * / % unary − map to add sub mul div mod neg.
    {"add", C::Math, pAB, pOutR, 0, kMathC, 0, {}, "a + b", rules::add},
    {"sub", C::Math, pAB, pOutR, 0, kMath, 0, {}, "a − b", rules::sub},
    {"mul", C::Math, pAB, pOutR, 0, kMathC, 0, {}, "a · b", rules::mul},
    {"div", C::Math, pAB, pOutR, 0, kMath, 0, {}, "a / b", rules::div},
    {"mod", C::Math, pAB, pOutR, 0, kMath, 0, {}, "a − b·floor(a/b) (result has the sign of b)"},
    {"neg", C::Math, pX, pOutR, 0, kMath, 0, {}, "−x", rules::neg},
    {"min", C::Math, pAB, pOutR, 0, kMathC, 0, {}, "min(a, b)"},
    {"max", C::Math, pAB, pOutR, 0, kMathC, 0, {}, "max(a, b)"},
    {"clip", C::Math, pClip, pOutR, 0, kMath, 0, {}, "clamp x to [lo, hi]", rules::clip},
    {"abs", C::Math, pX, pOutR, 0, kMath, 0, {}, "|x|"},
    {"sign", C::Math, pX, pOutR, 0, kMath, 0, {}, "−1, 0 or 1"},
    {"floor", C::Math, pX, pOutR, 0, kMath, 0, {}, "largest integer ≤ x"},
    {"frac", C::Math, pX, pOutR, 0, kMath, 0, {}, "x − floor(x)"},
    {"tan", C::Math, pX, pOutR, 0, kMath, 0, {}, "tan(x)"},
    {"tanh", C::Math, pX, pOutR, 0, kMath, 0, {}, "tanh(x)", rules::slopeOne},
    {"exp", C::Math, pX, pOutR, 0, kMath, 0, {}, "e^x"},
    {"log", C::Math, pX, pOutR, 0, kMath, 0, {}, "natural log"},
    {"pow", C::Math, pAB, pOutR, 0, kMath, 0, {}, "a^b"},
    {"atan2", C::Math, pYX, pOutR, 0, kMath, 0, {}, "the angle of (x, y) in [−π, π] (≤ 3e-6 rad, never NaN)"},  // MX.2
    {"sqrt", C::Math, pX, pOutR, 0, kMath, 0, {}, "√x"},
    {"sin", C::Math, pX, pOutR, 0, kMath, 0, {}, "sin(x), x in radians", rules::slopeOne},
    // Math (fast approximations; error bounds documented with the core fast-math functions, T0.4).
    {"fast_tan", C::Math, pX, pOutR, 0, kFast, 0, "tan", "approximate tan(x)"},
    {"fast_tanh", C::Math, pX, pOutR, 0, kFast, 0, "tanh", "approximate tanh(x)", rules::slopeOne},
    {"fast_exp", C::Math, pX, pOutR, 0, kFast, 0, "exp", "approximate e^x"},
    {"fast_log", C::Math, pX, pOutR, 0, kFast, 0, "log", "approximate natural log"},
    {"fast_pow", C::Math, pAB, pOutR, 0, kFast, 0, "pow", "approximate a^b"},
    {"fast_sqrt", C::Math, pX, pOutR, 0, kFast, 0, "sqrt", "approximate √x"},
    {"fast_sin", C::Math, pX, pOutR, 0, kFast, 0, "sin", "approximate sin(x)", rules::slopeOne},
    {"fast_cents_to_hz", C::Math, pCentsToHz, pOutR, 0, kFast, 0, "cents_to_hz", "approximate ref · 2^(cents/1200)"},
    {"fast_hz_to_cents", C::Math, pHzToCents, pOutR, 0, kFast, 0, "hz_to_cents", "approximate 1200 · log2(hz/ref)"},
    {"fast_db_to_gain", C::Math, pDb, pOutR, 0, kFast, 0, "db_to_gain", "approximate 10^(db/20)"},
    {"fast_gain_to_db", C::Math, pGain, pOutR, 0, kFast, 0, "gain_to_db", "approximate 20 · log10(gain)"},
    {"muladd", C::Math, pMulAdd, pOutR, 0, kMath, 0, {}, "a · b + c, fused (one rounding)", rules::muladd},
    // Conversions and selection.
    {"cents_to_hz", C::Math, pCentsToHz, pOutR, 0, kMath, 0, {}, "ref · 2^(cents/1200)"},
    {"hz_to_cents", C::Math, pHzToCents, pOutR, 0, kMath, 0, {}, "1200 · log2(hz/ref)"},
    {"db_to_gain", C::Math, pDb, pOutR, 0, kMath, 0, {}, "10^(db/20)"},
    {"gain_to_db", C::Math, pGain, pOutR, 0, kMath, 0, {}, "20 · log10(gain)"},
    {"select", C::Math, pSelect, pOutAny, 0, kMath, 0, {}, "cond ? a : b", rules::select},
    {"lerp", C::Math, pLerp, pOutR, 0, kMath, 0, {}, "a + (b − a)·t", rules::lerp},
    {"gate_to_real", C::Math, pGate, pOutR, 0, kMath, 0, {}, "false → 0, true → 1"},

    // Shaping.
    {"shaper", C::Shaping, pShaper, pOutR, 0, kMath, 0, {}, "transfer curve: table read by input value"},
    {"curve", C::Shaping, pCurve, pOutR, 0, kMath, 0, {}, "a control's curve: knob position → value (its slot's data)"},

    // Memory. delay*: time in seconds (the compiler multiplies by sr; the kernels take samples), max (const,
    // seconds) sizes the buffer (MX.15: max 0 and a time of one known value — a constant — size it to that time:
    // schedule.cpp maxDelayFramesOf). The read is clamped to at least 1 (linear, cubic: linear below 2) or 1.5 (allpass)
    // samples, so every interpolation tap is ≥ 1 sample old: that is what makes x a delayed input (Q14).
    {"z1", C::Memory, pZ1, pOutAny, sizeof(dsp::Z1State), kStateful, 0, {}, "one-sample delay (starts at init)", rules::z1},
    {"delay", C::Memory, pDelay, pOutR, kDelayState, kStateful | kVariableState | kBroadcast, 0, {},
     "delay line, linear read (≥ 1 sample)", rules::delayLinear},
    {"delay_allpass", C::Memory, pDelay, pOutR, kDelayState, kStateful | kVariableState | kBroadcast, 0, {},
     "delay line, allpass-interpolated read (≥ 1.5 samples)", rules::delayAllpass},
    {"delay_whole", C::Memory, pDelay, pOutR, kDelayState, kStateful | kVariableState | kBroadcast, 0, {},
     "delay line read at the nearest whole sample (≥ 1 sample; no interpolation: lossless)", rules::delayWhole},
    {"delay_cubic", C::Memory, pDelay, pOutR, kDelayState, kStateful | kVariableState | kBroadcast, 0, {},
     "delay line, cubic read (≥ 1 sample; linear below 2)", rules::delayCubic},
    // DT.2: delay_cubic whose read head glides (within an octave of pitch) or crossfades over `fade` seconds when
    // the time changes; DT.4: with `crossfade` 0 (Repitch) every change glides, a tape bend (pq/dsp/atoms.h
    // "delay_fade"); at rest exactly delay_cubic, so its response is that.
    {"delay_fade", C::Memory, pDelayFade, pOutR, kDelayState, kStateful | kVariableState | kBroadcast, 0, {},
     "delay line, cubic read whose head glides (repitch) or crossfades (crossfade ≥ 0.5, fade seconds) when the time jumps",
     rules::delayCubic},
    // T6.2: the delay line's kernel (linear read at a constant time: exact at whole samples), and the frames are
    // reported as the path's latency (pq/graph/latency.h). optimise() makes it a wire below half a sample.
    {"latency", C::Memory, pLatency, pOutR, kDelayState, kStateful | kVariableState | kBroadcast, 0, {},
     "pure delay of frames + round(time · sr) samples that reports its latency (plugin-delay compensation; a lookahead)",
     rules::latency, 0, latency_rules::frames},
    // MX.5: the lookahead's lead (pLead above): x unchanged, its frames reported as the path's latency. Structural (no
    // kernel, no state: the scheduler aliases x); optimise() folds `time` into the frames as for `latency`.
    {"lead", C::Structure, pLead, pOutR, 0, kBroadcast, 0, {}, "x as it is, reporting frames + round(time · sr) of latency (a lookahead's lead)",
     rules::identity, 0, latency_rules::frames},
    // DY.1: the dynamics atoms (pq/dsp/atoms.h "Dynamics"). follow: nonlinear (attack ≠ release), no response rule.
    // window: max / min are nonlinear; the mean is a moving average, but its length is a state const the rule does
    // not see, so neither has one.
    {"follow", C::Memory, pFollow, pOutR, sizeof(dsp::FollowState), kStateful | kBroadcast, 0, {},
     "envelope follower: one pole, attack while x rises above it, release while it falls (time constants, s)"},
    {"window", C::Memory, pWindow, pOutR, sizeof(dsp::WindowState), kStateful | kVariableState | kBroadcast, 0, {},
     "max / min / mean of the last time seconds of x (op 0 max, 1 min, 2 mean)"},
    // DY.5: nonlinear (a max of magnitudes), no response rule; its 6-frame group delay is not latency (no latency rule:
    // the Limiter delays its audio itself, so toggling True Peak never replans PDC).
    {"truepeak", C::Memory, pTruePeak, pOutR, sizeof(dsp::TruePeakState), kStateful | kBroadcast, 0, {},
     "ITU-R BS.1770-4 true-peak estimate (4x oversampled |x|) about 6 samples ago; reports no latency"},
    {"samplehold", C::Memory, pSampleHold, pOutR, sizeof(dsp::SampleHoldState), kStateful | kBroadcast, 0, {},
     "x sampled on each rising edge of trig"},
    {"latch", C::Memory, pLatch, pOutAny, sizeof(dsp::LatchState), kStateful, 0, {},
     "x while enable, else the last value"},
    // EQ.1: the filter / EQ core (a band's circuit, docs/plans/EQ.md).
    // EQ.1b: the state is sized by the sections its mode / stages give (the header here; the scheduler adds them).
    {"svf", C::Memory, pSvf, pOutRAudio, dsp::kSvfHeaderBytes, kStateful | kVariableState | kBroadcast, 0, {},
     "state-variable filter cascade: mode (lp hp bp notch bell lowshelf highshelf allpass), stages 1..64, matched "
     "or bilinear prewarp", rules::svf, sizeof(rules::SvfRuleCache)},

    // Logic. Comparators (real → bool): < <= > >= == != map to lt le gt ge eq ne; && || ^^ ! map to and or xor not.
    {"lt", C::Logic, pAB, pOutB, 0, kMath, 0, {}, "a < b"},
    {"le", C::Logic, pAB, pOutB, 0, kMath, 0, {}, "a ≤ b"},
    {"gt", C::Logic, pAB, pOutB, 0, kMath, 0, {}, "a > b"},
    {"ge", C::Logic, pAB, pOutB, 0, kMath, 0, {}, "a ≥ b"},
    // eq/ne also compare bools; infer() rewrites those to not(xor) / xor (the dsp comparators are real-only).
    {"eq", C::Logic, pAnyAB, pOutB, 0, kMathC, 0, {}, "a == b (both real or both bool)"},
    {"ne", C::Logic, pAnyAB, pOutB, 0, kMathC, 0, {}, "a != b (both real or both bool)"},
    {"and", C::Logic, pBoolAB, pOutB, 0, kMathC, 0, {}, "a ∧ b"},
    {"or", C::Logic, pBoolAB, pOutB, 0, kMathC, 0, {}, "a ∨ b"},
    {"xor", C::Logic, pBoolAB, pOutB, 0, kMathC, 0, {}, "a ⊕ b"},
    {"nand", C::Logic, pBoolAB, pOutB, 0, kMathC, 0, {}, "¬(a ∧ b)"},
    {"nor", C::Logic, pBoolAB, pOutB, 0, kMathC, 0, {}, "¬(a ∨ b)"},
    {"not", C::Logic, pBoolX, pOutB, 0, kMath, 0, {}, "¬x"},
    {"schmitt", C::Logic, pSchmitt, pOutBAudio, sizeof(dsp::SchmittState), kStateful | kBroadcast, 0, {},
     "true above hi, false below lo, else unchanged"},
    {"rise", C::Logic, pBoolX, pOutBAudio, kEdgeState, kStateful, 0, {}, "true for one sample when x goes false → true"},
    {"fall", C::Logic, pBoolX, pOutBAudio, kEdgeState, kStateful, 0, {}, "true for one sample when x goes true → false"},
    {"change", C::Logic, pBoolX, pOutBAudio, kEdgeState, kStateful, 0, {}, "true for one sample when x changes"},
    // Flip-flops are srff/dff/tff, not sr/d/t: `sr` is the sample-rate constant (PATCH_LANGUAGE §3).
    {"srff", C::Logic, pSrff, pQ, kFlipFlopState, kStateful, 0, {}, "set/reset flip-flop (reset wins)"},
    {"dff", C::Logic, pDff, pQ, kFlipFlopState, kStateful, 0, {}, "D flip-flop: q = d on each rising clk"},
    {"tff", C::Logic, pTff, pQ, kFlipFlopState, kStateful, 0, {}, "T flip-flop: q toggles on each rising clk while t"},
    {"counter", C::Logic, pCounter, pOutRAudio, sizeof(dsp::CounterState), kStateful, 0, {},
     "+1 on rising up, −1 on rising down, 0 while reset; wraps within [0, wrap − 1] when wrap ≥ 1"},
    {"clockdiv", C::Logic, pClockdiv, pOutBAudio, sizeof(dsp::ClockDivState), kStateful, 0, {},
     "passes every div-th clk pulse (the first one included)"},
    {"mux", C::Logic, pMux, pOutAny, 0, kVariadicInputs, 2, {}, "in[clamp(floor(index))]", rules::mux},
    {"demux", C::Logic, pDemuxIn, pOutAny, 0, kVariadicOutputs, 2, {}, "x to out[floor(index)], others 0/false", rules::demux},
    {"pulse", C::Logic, pPulse, pOutBAudio, sizeof(dsp::PulseState), kStateful, 0, {},
     "one-sample pulse when the instance starts, then every period seconds (period ≤ 0: once)"},
    {"timer", C::Logic, pTimer, pOutBAudio, sizeof(dsp::TimerState), kStateful, 0, {},
     "true for dur seconds from each rising trig"},

    // Structure: x[i] is channel(x, i); a tuple (a, b, …) is pack(a, b, …).
    {"channel", C::Structure, pChannel, pChannelOut, 0, 0, 0, {}, "channel i of a multichannel signal", rules::identity},
    {"pack", C::Structure, pPack, pOutAny, 0, kVariadicInputs, 2, {}, "channels side by side (a, b, …)", rules::identity},
    // Voice → global reducers (SPEC §7.4). infer() inserts voice_sum where a voice signal meets a global input;
    // calling one explicitly is the per-wire override. A global x passes through unchanged. On bools, sum is any
    // (or); highest/lowest are or/and; loudest is the value with the largest magnitude.
    {"voice_sum", C::Structure, pReduce, pReduceOut, 0, 0, 0, {}, "sum over the active voices (bool: any)"},
    {"voice_last", C::Structure, pReduce, pReduceOut, 0, 0, 0, {}, "value of the most recently started voice"},
    {"voice_highest", C::Structure, pReduce, pReduceOut, 0, 0, 0, {}, "largest value over the active voices"},
    {"voice_lowest", C::Structure, pReduce, pReduceOut, 0, 0, 0, {}, "smallest value over the active voices"},
    {"voice_loudest", C::Structure, pReduce, pReduceOut, 0, 0, 0, {}, "value with the largest |x| over the voices"},

    // Voice sources (SPEC §7.2 Events and voices).
    {"voice.hz", C::Voice, kNoPorts, pVoiceRA, 0, kNeedsVoice, 0, {}, "voice frequency, float32 Hz"},
    {"voice.cents", C::Voice, kNoPorts, pVoiceRA, 0, kNeedsVoice, 0, {}, "voice pitch in cents from the reference"},
    {"voice.gate", C::Voice, kNoPorts, pVoiceBA, 0, kNeedsVoice, 0, {}, "true while the note is held"},
    {"voice.trigger", C::Voice, kNoPorts, pVoiceBA, 0, kNeedsVoice, 0, {}, "true for one sample at note start"},
    {"voice.velocity", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {}, "note-on velocity 0..1"},
    {"voice.release", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {}, "note-off velocity 0..1"},
    {"voice.ratio", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {}, "pitch as a ratio of its anchor"},
    {"voice.harmonic", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {}, "harmonic number for harmonic pitches"},
    {"voice.unisonCount", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {}, "number of unison voices"},
    {"voice.index", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {}, "index within the unison group"},
    {"voice.degree", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {},
     "degree of a Degree note in its tuning signal (NaN for other notes)"},
    {"voice.equave", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {},
     "equave of a Degree note in its tuning signal (NaN for other notes)"},
    {"voice.tuning", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {},
     "the tuning node a note follows in its track patch (1, 2, …; 0 for a static pitch)"},
    // T4.17: an Instrument Rack's key zones read it (decided at note-on; a zone edit never steps a sounding voice).
    {"voice.noteHz", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {},
     "the note's Hz at its note-on (param rate: glides, pitch events and retunes do not move it)"},
    {"voice.noteDegree", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {},
     "the note's absolute degree in its own tuning at its note-on (fractional between degrees; NaN if unknown)"},
    // SM.1: a Sampler's Slice mode picks its slice by it (slice n = key 36 + n).
    {"voice.key", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {},
     "the note's MIDI key at its note-on (drawn notes: 60 + degree, the .kbm key or the nearest 12-TET key; -1 if none)"},
    // VP.10b: per-note expression (MPE pressure / poly aftertouch, CC 74; recorded / drawn note curves). Param rate:
    // the latest value of the block, smoothed per lane by the schedule's param ramps wherever audio reads it.
    {"voice.pressure", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {},
     "the note's pressure 0..1 (MPE channel pressure, poly aftertouch, its pressure curve; 0 at note-on)"},
    {"voice.timbre", C::Voice, kNoPorts, pVoiceRP, 0, kNeedsVoice, 0, {},
     "the note's timbre 0..1 (MPE CC 74, its timbre curve; 0.5 at note-on)"},
    // Tuning as a signal (T2.6). infer() consumes tune_voices: within every subcircuit the calling patch
    // instantiates, voice.hz reads `hz` and (when connected) voice.cents reads `cents`.
    {"tuning_hz", C::Math, pTuningHz, pTuningHzOut, 0, 0, 0, {},
     "pitch of a degree in an EDO/MOS tuning table at a modulatable generator/period/stretch/reference (else hz)"},
    {"tune_voices", C::Structure, pTuneVoices, kNoPorts, 0, kNeedsVoice | kSideEffect, 0, {},
     "voice.hz (and voice.cents) of the subcircuits this patch instantiates"},
    // Smoothed gains (T3.17-fix2, the mixer): a param gain at block rate, smoothed per sample only while it moves.
    {"gain", C::Math, pGainIn, pOutRAudio, sizeof(dsp::GainState), kStateful | kBroadcast, 0, {},
     "x · g, g smoothed (one-pole, time) when it changes; settled: one multiply; start 1: no fade-in from 0", rules::gain},
    {"gain_add", C::Math, pGainAddIn, pOutRAudio, sizeof(dsp::GainState), kStateful | kBroadcast, 0, {},
     "acc + x · g, g smoothed as in gain; settled at 0: acc passes through (a closed send costs nothing)", rules::gainAdd},

    // Transport and sample rate.
    {"transport.bpm", C::Transport, kNoPorts, pGlobalRP, 0, kNeedsTransport, 0, {}, "tempo in BPM"},
    {"transport.beat", C::Transport, kNoPorts, pGlobalRA, 0, kNeedsTransport, 0, {}, "position in beats"},
    {"transport.beatMod", C::Transport, kNoPorts, pGlobalRA, 0, kNeedsTransport, 0, {},
     "position in beats less the nearest multiple of 192: exact far into a song (synced phases)"},
    {"transport.barPhase", C::Transport, kNoPorts, pGlobalRA, 0, kNeedsTransport, 0, {}, "phase within the bar 0..1"},
    {"transport.playing", C::Transport, kNoPorts, pGlobalBP, 0, kNeedsTransport, 0, {}, "true while playing"},
    {"sr", C::Transport, kNoPorts, pGlobalRC, 0, 0, 0, {}, "sample rate (const after specialisation)"},

    // Samples and I/O.
    {"sample_read_linear", C::Sample, pSampleRead, pSampleReadOut, sizeof(dsp::SampleReadState), kStateful, 0, {},
     "stereo sample playback at rate (1: the file's speed), linear interpolation; loops when loopEnd > loopStart"},
    {"sample_read_cubic", C::Sample, pSampleRead, pSampleReadOut, sizeof(dsp::SampleReadState), kStateful, 0, {},
     "stereo sample playback at rate (1: the file's speed), cubic interpolation; loops when loopEnd > loopStart"},
    {"sample_pos_linear", C::Sample, pSamplePos, pOutR, 0, kBroadcast, 0, {},
     "sample value at frame position pos (linear interpolation; 0 outside the buffer)"},
    {"sample_pos_cubic", C::Sample, pSamplePos, pOutR, 0, kBroadcast, 0, {},
     "sample value at frame position pos (cubic interpolation; 0 outside the buffer)"},
    {"sample_slice", C::Sample, pSampleSlice, pSampleSliceOut, 0, 0, 0, {},
     "the slice of key (slice n = key − 36) in the sample's slice table: its start and end frames (units 1: 0 … 1)"},
    {"sample_scrub", C::Sample, pSampleScrub, pSampleScrubOut, sizeof(dsp::SampleScrubState), kStateful, 0, {},
     "stereo read at position pos (0 … 1 of the sample), the mip level from its slope"},
    {"sampler_warp", C::Sample, pSamplerWarp, pSampleReadOut, sizeof(dsp::SamplerWarpState), kStateful, 0, {},
     "stereo Beats / Tones / Texture / Complex / Complex Pro playback of the sample at its own pitch × rate, following "
     "bpm from the reset"},
    {"granular", C::Sample, pGranular, pSampleReadOut, sizeof(dsp::GranularState), kStateful, 0, {},
     "stereo granulator over the sample: Classic / Loop / Cloud grains with sprays, shapes, freeze and harmonic ratios"},
    {"convolve", C::Sample, pConvolve, pConvolveOut, sizeof(dsp::ConvolveState), kStateful, 0, {},
     "stereo convolution with the slot's impulse response (zero latency; partitioned FFT)"},
    {"widen", C::Memory, pWiden, pConvolveOut, sizeof(dsp::WidenState), kStateful | kVariableState, 0, {},
     "stereo widener: out = x + g·D(mid), right = right − g·D(mid), D a delay through all-passes (the mono sum is kept)"},
    {"transient", C::Memory, pTransient, pTransientOut, sizeof(dsp::TransientState), kStateful, 0, {},
     "transient detector (ST4b's): out = the transient amount 0 … 1 of the louder channel, bang one sample at Threshold"},
    {"crossover", C::Memory, pCrossover, pCrossoverOut, sizeof(dsp::CrossoverState), kStateful, 0, {},
     "phase-compensated stereo crossover tree: 2 … 5 bands at f1 … f4, 6 | 12 | 24 dB/oct (LR), the bands sum to an allpass"},
    // VS.11: a gain that follows the sound (nonlinear), no response rule: a band's display holds its share (group_response.cpp).
    {"band_dynamics", C::Memory, pBandDynamics, pOutRAudio, sizeof(dsp::BandDynamicsState), kStateful, 0, {},
     "how much of an EQ band's filter is applied (0 … 1), by the level in the band over threshold: ratio, attack, release"},
    {"side_band", C::Memory, pSideBand, pConvolveOut, sizeof(dsp::SideBandState), kStateful, 0, {},
     "the stereo side only between lo and hi (Hz): below lo and above hi the output is mono (the mono sum keeps its level, its phase turns)"},
    // MC.1: a gain that follows the sound (nonlinear), no response rule.
    {"level_gain", C::Memory, pLevelGain, pLevelGainOut, sizeof(dsp::LevelGainState), kStateful, 0, {},
     "a stereo pair's gain by its level: a slope over `above` dB and one under `below` dB, soft knee, attack, release, amount"},
    {"track.in", C::Io, kNoPorts, pGlobalAudioN, 0, 0, 0, {}, "the track's input (trackInput(0))"},
    {"trackInput", C::Io, pTrackInput, pGlobalAudioN, 0, 0, 0, {},
     "the device input channels bound to input slot `slot` (RT.2: one slot per audio track, its clip slot)"},
    {"sidechain.in", C::Io, kNoPorts, pGlobalAudioN, 0, 0, 0, {}, "the device's sidechain input"},
    {"send", C::Io, pSend, kNoPorts, 0, kSideEffect | kBroadcast, 0, {}, "add x into bus"},
    {"voice_tap", C::Io, pVoiceTap, kNoPorts, sizeof(dsp::VoiceTapState), kStateful | kSideEffect, 0, {},
     "samples x per voice into a meta module's voice tap (its face's dots); costs nothing unwatched"},
    {"signal_tap", C::Io, pSignalTap, kNoPorts, 0, kSideEffect, 0, {},
     "copies a device's input and output into an analysis tap (spectrum, response); costs nothing unwatched"},
    {"trace_tap", C::Io, pTraceTap, kNoPorts, 0, kSideEffect | kVariadicInputs, 1, {},
     "copies its signals (x, x, …) into one analysis tap, a channel each, sample-aligned; costs nothing unwatched"},
    {"clipPlayer", C::Io, pClipPlayer, pGlobalAudioN, 0, kStateful | kVariableState | kNeedsTransport, 0, {},
     "native warp-engine playback of clip (SPEC §9.4)"},
    // VP.4: one call per block into the plugin slot (engine-owned instance; never per voice, never in a loop).
    {"plugin", C::Io, pPlugin, pPluginOut, 0, kStateful | kSideEffect | kNeedsTransport | kVariadicInputs, 0, {},
     "a hosted VST3 / CLAP plugin: main + sidechain in, exposed params (id hi, id lo, value) → main out", nullptr, 0,
     latency_rules::frames},

    // Oversample region converters (TMM.6; compiler-inserted, never written in text).
    {"oversample_up", C::Structure, pOversampleR, pOutRAudio, sizeof(dsp::OversampleState), kStateful | kInternal, 0, {},
     "×factor upsampling into an oversample region (polyphase IIR half-bands)", rules::oversampleUp, 0,
     latency_rules::converter},
    {"oversample_down", C::Structure, pOversampleR, pOutRAudio, sizeof(dsp::OversampleState), kStateful | kInternal, 0,
     {}, "×factor decimation out of an oversample region (polyphase IIR half-bands)", rules::oversampleDown, 0,
     latency_rules::converter},
    {"oversample_phase", C::Structure, pOversampleR, pOutRAudio, sizeof(dsp::OversamplePhaseState),
     kStateful | kInternal, 0, {}, "×factor phase upsampling (unwrapped linear interpolation)"},
    {"oversample_hold", C::Structure, pOversampleB, pOutBAudio, 0, kInternal, 0, {},
     "×factor bool upsampling (each value held)"},
    {"oversample_any", C::Structure, pOversampleB, pOutBAudio, 0, kInternal, 0, {},
     "×factor bool decimation (high when any sub-sample is)"},
};

constexpr uint32_t kAtomCount = static_cast<uint32_t>(std::size(kAtoms));
static_assert(kAtomCount < 0xFFFF, "AtomId is 16-bit");

std::array<AtomId, kAtomCount> sortedIds() {
  std::array<AtomId, kAtomCount> ids{};
  for (uint32_t i = 0; i < kAtomCount; ++i) ids[i] = static_cast<AtomId>(i);
  std::sort(ids.begin(), ids.end(), [](AtomId a, AtomId b) { return kAtoms[a].name < kAtoms[b].name; });
  return ids;
}

}  // namespace

std::string_view toText(AtomCategory c) noexcept {
  switch (c) {
    case AtomCategory::Generator: return "generator";
    case AtomCategory::Math: return "math";
    case AtomCategory::Shaping: return "shaping";
    case AtomCategory::Memory: return "memory";
    case AtomCategory::Logic: return "logic";
    case AtomCategory::Structure: return "structure";
    case AtomCategory::Voice: return "voice";
    case AtomCategory::Transport: return "transport";
    case AtomCategory::Sample: return "sample";
    case AtomCategory::Io: return "io";
  }
  return "?";
}

uint32_t AtomSignature::fixedInputs() const noexcept {
  const auto n = static_cast<uint32_t>(inputs.size());
  return has(atom_flags::kVariadicInputs) ? n - 1 : n;
}

uint32_t AtomSignature::fixedOutputs() const noexcept {
  const auto n = static_cast<uint32_t>(outputs.size());
  return has(atom_flags::kVariadicOutputs) ? n - 1 : n;
}

AtomRegistry::AtomRegistry() : atoms_(kAtoms) {
  static const std::array<AtomId, kAtomCount> ids = sortedIds();
  byName_ = ids;
#ifndef NDEBUG
  for (uint32_t i = 1; i < kAtomCount; ++i) assert(kAtoms[ids[i - 1]].name != kAtoms[ids[i]].name && "duplicate atom");
#endif
}

const AtomRegistry& AtomRegistry::builtin() {
  static const AtomRegistry registry;
  return registry;
}

std::optional<AtomId> AtomRegistry::find(std::string_view name) const noexcept {
  const auto it = std::lower_bound(byName_.begin(), byName_.end(), name,
                                   [this](AtomId id, std::string_view n) { return atoms_[id].name < n; });
  if (it != byName_.end() && atoms_[*it].name == name) return *it;
  return std::nullopt;
}

AtomId atomId(std::string_view name) noexcept {
  const auto id = AtomRegistry::builtin().find(name);
  // A literal atom name that does not exist is a programming error, never a user error (user text goes through
  // find()), so stop instead of returning some other atom.
  if (!id) std::abort();
  return *id;
}

const AtomSignature& atomSignature(AtomId id) noexcept { return AtomRegistry::builtin().get(id); }

}  // namespace pq::graph
