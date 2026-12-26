// AL.1: Ableton Live Sets into the project — see pq/document/als_import.h.

#include "pq/document/als_import.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <numbers>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <utility>

#include <pugixml.hpp>
#include <zlib.h>

#include "edit_common.h"
#include "pq/core/file_io.h"
#include "pq/document/input_map.h"
#include "pq/document/lanes.h"
#include "pq/document/drum_kit.h"
#include "pq/document/meta.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_imager.h"
#include "pq/document/modules_lanes.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/racks.h"
#include "pq/document/wire_depth.h"
#include "pq/meta/registry.h"
#include "pq/meta/wavetable.h"
#include "pq/meta/wavetable_factory.h"
#include "pq/dsp/curve.h"
#include "pq/dsp/frame_table_build.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_tracks.h"

namespace pq::doc {

namespace {

namespace fs = std::filesystem;

// The gzip'd bytes inflated (a plain XML file as it is). At most 1 GB of XML.
Result<std::string> inflateAls(std::span<const uint8_t> bytes) {
  if (bytes.size() < 2 || bytes[0] != 0x1f || bytes[1] != 0x8b) return std::string(bytes.begin(), bytes.end());
  z_stream z{};
  if (inflateInit2(&z, 16 + MAX_WBITS) != Z_OK) return Error{ErrorCode::Io, "zlib init failed", {}};
  std::string out;
  out.resize(std::max<size_t>(bytes.size() * 8, 1 << 16));
  z.next_in = const_cast<Bytef*>(bytes.data());
  z.avail_in = static_cast<uInt>(bytes.size());
  int r = Z_OK;
  while (r != Z_STREAM_END) {
    if (z.total_out >= out.size()) {
      if (out.size() >= (size_t{1} << 30)) {
        inflateEnd(&z);
        return Error{ErrorCode::InvalidArgument, "the set is larger than 1 GB unpacked", {}};
      }
      out.resize(out.size() * 2);
    }
    z.next_out = reinterpret_cast<Bytef*>(out.data() + z.total_out);
    z.avail_out = static_cast<uInt>(out.size() - z.total_out);
    r = inflate(&z, Z_NO_FLUSH);
    if (r == Z_BUF_ERROR && z.avail_in == 0) break;  // truncated
    if (r != Z_OK && r != Z_STREAM_END && r != Z_BUF_ERROR) {
      inflateEnd(&z);
      return Error{ErrorCode::Io, "the set's gzip stream is damaged", {}};
    }
  }
  out.resize(z.total_out);
  inflateEnd(&z);
  if (r != Z_STREAM_END) return Error{ErrorCode::Io, "the set's gzip stream is cut short", {}};
  return out;
}

// <X Value="…"/> under `n`.
pugi::xml_node child(pugi::xml_node n, const char* name) { return n.child(name); }
double val(pugi::xml_node n, const char* name, double def = 0.0) {
  const pugi::xml_node c = n.child(name);
  return c ? c.attribute("Value").as_double(def) : def;
}
bool valBool(pugi::xml_node n, const char* name, bool def = false) {
  const pugi::xml_node c = n.child(name);
  if (!c) return def;
  const std::string v = c.attribute("Value").as_string();
  return v == "true" || v == "1";
}
std::string valStr(pugi::xml_node n, const char* name) { return n.child(name).attribute("Value").as_string(); }

// The events of a parameter's arrangement automation: Live 10+ keeps them in the track's AutomationEnvelopes by the
// parameter's AutomationTarget id; Live 9 inline under the parameter. Live's default event (time ≈ −63072000) is not
// a point.
using Envelopes = std::unordered_map<int64_t, pugi::xml_node>;  // target id → <Events>
Envelopes envelopesOf(pugi::xml_node track) {
  Envelopes e;
  for (pugi::xml_node env : track.child("AutomationEnvelopes").child("Envelopes").children("AutomationEnvelope")) {
    const int64_t id = env.child("EnvelopeTarget").child("PointeeId").attribute("Value").as_llong(-1);
    if (id >= 0) e[id] = env.child("Automation").child("Events");
  }
  return e;
}
std::vector<AlsPoint> pointsOf(pugi::xml_node param, const Envelopes& envs) {
  pugi::xml_node events;
  const int64_t id = param.child("AutomationTarget").attribute("Id").as_llong(-1);
  if (const auto it = envs.find(id); id >= 0 && it != envs.end()) events = it->second;
  if (!events) events = param.child("ArrangerAutomation").child("Events");
  std::vector<AlsPoint> out;
  for (pugi::xml_node ev : events.children()) {
    const double t = ev.attribute("Time").as_double();
    if (t < -1e6) continue;  // the parameter's default, not a point
    const std::string v = ev.attribute("Value").as_string();
    out.push_back({t, v == "true" ? 1.0 : v == "false" ? 0.0 : ev.attribute("Value").as_double()});
  }
  std::stable_sort(out.begin(), out.end(), [](const AlsPoint& a, const AlsPoint& b) { return a.time < b.time; });
  return out;
}
uint32_t envelopeCount(const Envelopes& envs) {
  uint32_t n = 0;
  for (const auto& [id, events] : envs)
    if (events.first_child()) ++n;
  return n;
}

std::string trackName(pugi::xml_node t) {
  const pugi::xml_node n = t.child("Name");
  std::string s = valStr(n, "UserName");
  if (s.empty()) s = valStr(n, "EffectiveName");
  return s;
}
int32_t colourOf(pugi::xml_node n) {
  if (pugi::xml_node c = n.child("Color")) return c.attribute("Value").as_int(-1);
  if (pugi::xml_node c = n.child("ColorIndex")) return c.attribute("Value").as_int(-1);
  return -1;
}

// A sample's file: Live 10+ FileRef/Path and RelativePath values; Live 9 RelativePathElement dirs + Name.
void fileRefOf(pugi::xml_node fr, std::string& path, std::string& relativePath) {
  path = valStr(fr, "Path");
  if (pugi::xml_node rp = fr.child("RelativePath"); rp && rp.attribute("Value")) {
    relativePath = rp.attribute("Value").as_string();
  } else if (rp) {
    for (pugi::xml_node d : rp.children("RelativePathElement")) relativePath += std::string(d.attribute("Dir").as_string()) + "/";
    relativePath += valStr(fr, "Name");
  }
  if (path.empty() && !valStr(fr, "Name").empty() && relativePath.empty()) relativePath = valStr(fr, "Name");
}

// AL.2 / AL.3: every <Name><Manual Value="…"/> under `n` (seven levels deep at most), by path ("Lfo/Frequency"), with
// its macro mapping and its arrangement automation. Not into what deviceOf reads itself.
bool readsItself(std::string_view name) {
  return name == "Branches" || name == "ReturnBranches" || name == "MultiSampleMap" || name == "PluginDesc" ||
         name == "ParameterList" || name == "SourceContext" || name == "LastPresetRef";
}
void readParams(pugi::xml_node n, const std::string& prefix, int depth, const Envelopes& envs, AlsDevice& d) {
  for (pugi::xml_node c : n.children()) {
    if (c.type() != pugi::node_element || readsItself(c.name())) continue;
    const std::string path = prefix.empty() ? std::string(c.name()) : prefix + "/" + c.name();
    if (const pugi::xml_node m = c.child("Manual")) {
      if (const pugi::xml_attribute v = m.attribute("Value")) {
        const std::string_view t = v.value();
        d.params[path] = t == "true" ? 1.0 : t == "false" ? 0.0 : v.as_double();
      }
      if (const pugi::xml_node km = c.child("KeyMidi"); km && val(km, "Channel", -1) == 16.0 && !valBool(km, "IsNote")) {
        const pugi::xml_node r = c.child("MidiControllerRange");
        const int32_t macro = static_cast<int32_t>(val(km, "NoteOrController", -1));
        if (macro >= 0 && macro < 16) d.macroMaps[path] = AlsMacroMap{macro, val(r, "Min", 0.0), val(r, "Max", 1.0)};
      }
      if (std::vector<AlsPoint> pts = pointsOf(c, envs); !pts.empty()) d.automation[path] = std::move(pts);
      continue;
    }
    if (depth < 6 && c.first_child()) readParams(c, path, depth + 1, envs, d);
  }
}

// Hex digits (whitespace between them ignored) → bytes; an odd digit at the end is dropped.
std::vector<uint8_t> hexBytes(std::string_view s) {
  std::vector<uint8_t> out;
  out.reserve(s.size() / 2);
  int hi = -1;
  for (const char ch : s) {
    int v = -1;
    if (ch >= '0' && ch <= '9') v = ch - '0';
    else if (ch >= 'a' && ch <= 'f') v = ch - 'a' + 10;
    else if (ch >= 'A' && ch <= 'F') v = ch - 'A' + 10;
    if (v < 0) continue;
    if (hi < 0) hi = v;
    else out.push_back(static_cast<uint8_t>(hi << 4 | v)), hi = -1;
  }
  return out;
}

// Live's VST3 class id (four int32 fields: the FUID's longs) → the TUID's 16 bytes in hex as the host names it (VST3
// SDK INLINE_UID, COM-compatible on Windows: l1 little-endian, l2 as two little-endian halves high first, l3 and l4
// big-endian).
std::string vst3Uid(pugi::xml_node uid) {
  uint32_t l[4];
  for (int i = 0; i < 4; ++i) l[i] = static_cast<uint32_t>(uid.child(("Fields." + std::to_string(i)).c_str()).attribute("Value").as_llong());
  const uint8_t b[16] = {uint8_t(l[0]),       uint8_t(l[0] >> 8),  uint8_t(l[0] >> 16), uint8_t(l[0] >> 24),
                         uint8_t(l[1] >> 16), uint8_t(l[1] >> 24), uint8_t(l[1]),       uint8_t(l[1] >> 8),
                         uint8_t(l[2] >> 24), uint8_t(l[2] >> 16), uint8_t(l[2] >> 8),  uint8_t(l[2]),
                         uint8_t(l[3] >> 24), uint8_t(l[3] >> 16), uint8_t(l[3] >> 8),  uint8_t(l[3])};
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string s;
  for (const uint8_t x : b) s += kHex[x >> 4], s += kHex[x & 15];
  return s;
}

// ---- Live's Operator (importAls operatorFrom) -------------------------------------------------------------------------
constexpr double kOperatorUserWave = 22.0;  // Operator.N/WaveForm: the partials the user drew
constexpr int kOperatorPartials = 64;
constexpr double kOperatorOff = 0.0004;     // Live's lowest level, −70 dB (0.000316), is its −inf
// A modulator at level 1 moves the phase it modulates by ±2 cycles (±4π). Measured on Live's own preset previews.
constexpr double kOperatorFmCycles = 2.0;
constexpr double kOperatorFilterEnvOctaves = 9.0;  // the filter envelope at 100 % (Live's manual)

// Globals/Algorithm: where each oscillator A … D goes, one bit per oscillator it modulates (A 1, B 2, C 4) and
// kOperatorToOut. `known`: 0, 7 and 10 are checked against the previews of Live's own presets, 8 by the user wave it
// carries alone; the order of the others is from memory, and the report says so.
constexpr uint8_t kOperatorToOut = 16;
struct OperatorAlgorithm {
  std::array<uint8_t, 4> to;
  bool known;
};
constexpr OperatorAlgorithm kOperatorAlgorithms[] = {
    {{16, 1, 2, 4}, true},     // D > C > B > A
    {{16, 1, 2, 2}, false},    // (C + D) > B > A
    {{16, 1, 1, 4}, false},    // D > C > A, B > A
    {{16, 1, 2, 1}, false},    // C > B > A, D > A
    {{16, 1, 1, 1}, false},    // (B + C + D) > A
    {{16, 16, 2, 4}, false},   // A | D > C > B
    {{16, 16, 2, 2}, false},   // A | (C + D) > B
    {{16, 1, 16, 4}, true},    // B > A | D > C
    {{16, 16, 16, 4}, true},   // A | B | D > C
    {{16, 16, 16, 7}, false},  // D > each of A, B, C
    {{16, 16, 16, 16}, true},  // A | B | C | D
};

// One cycle of Operator's wave `w` (Operator.N/WaveForm: 0 Sine; 1, 2 a sine of 4 and 8 bits; 3 … 9 a saw of 3, 4, 6, 8, 16,
// 32, 64 partials, 10 Saw D; 11 … 18 the squares alike; 19 Triangle; 22 the user's partials). Empty: a sine (ours
// already). nullopt: no cycle (20, 21: noise).
std::optional<std::vector<float>> operatorCycle(const AlsDevice& d, const std::string& osc) {
  const int w = static_cast<int>(std::lround(d.param(osc + "WaveForm", 0.0)));
  constexpr double kTau = 2.0 * std::numbers::pi;
  constexpr int kCounts[] = {3, 4, 6, 8, 16, 32, 64};
  if (w <= 0) return std::vector<float>{};
  std::vector<double> y(dsp::kKeyframeCycle, 0.0);
  const auto n = static_cast<double>(y.size());
  auto partial = [&](int k, double a) {
    for (size_t i = 0; i < y.size(); ++i) y[i] += a * std::sin(kTau * k * static_cast<double>(i) / n);
  };
  if (w <= 2) {
    const double steps = w == 1 ? 7.0 : 127.0;
    for (size_t i = 0; i < y.size(); ++i) y[i] = std::round(steps * std::sin(kTau * static_cast<double>(i) / n)) / steps;
  } else if (w <= 9) {
    for (int k = 1; k <= kCounts[w - 3]; ++k) partial(k, 2.0 / (std::numbers::pi * k));
  } else if (w == 10) {
    for (size_t i = 0; i < y.size(); ++i) y[i] = 1.0 - 2.0 * static_cast<double>(i) / n;
  } else if (w <= 17) {
    for (int k = 1; k <= kCounts[w - 11]; k += 2) partial(k, 4.0 / (std::numbers::pi * k));
  } else if (w == 18) {
    for (size_t i = 0; i < y.size(); ++i) y[i] = i < y.size() / 2 ? 1.0 : -1.0;
  } else if (w == 19) {
    for (size_t i = 0; i < y.size(); ++i) y[i] = 2.0 / std::numbers::pi * std::asin(std::sin(kTau * static_cast<double>(i) / n));
  } else if (w == static_cast<int>(kOperatorUserWave)) {
    for (int k = 0; k < kOperatorPartials; ++k)
      if (const double a = d.param(osc + "UserHarmonics/" + std::to_string(k), 0.0); a != 0.0) partial(k + 1, a);
    double top = 0.0;
    for (const double v : y) top = std::max(top, std::abs(v));
    if (top > 0.0 && d.param(osc + "UserHarmonics/Normalize", 1.0) >= 0.5)
      for (double& v : y) v /= top;
  } else {
    return std::nullopt;
  }
  std::vector<float> cycle(y.size());
  for (size_t i = 0; i < y.size(); ++i) cycle[i] = static_cast<float>(y[i]);
  return cycle;
}

// Live's envelope has four levels (initial, peak, sustain, end); ours goes 0 → 1 → sustain → 0. What of ours is Live's, as
// base + span · ours. `exact`: nothing of it is lost.
struct EnvelopeFit {
  enum class Shape : uint8_t {
    Adsr,  // attack, decay, sustain, release as they are
    Fall,  // only the initial level is off the rest: Live's attack is our decay
    Rise,  // the sustain is beyond the peak: one attack over Live's attack and decay
  };
  Shape shape = Shape::Adsr;
  double base = 0.0, span = 0.0, sustain = 1.0;  // span 0: it stays at base
  bool atPeak = false;                           // it starts there: no attack
  bool exact = true;
};
EnvelopeFit fitEnvelope(double initial, double peak, double sustain, double end) {
  EnvelopeFit f;
  f.base = end;
  const double di = initial - end, dp = peak - end, ds = sustain - end;
  const double same = 1e-3 * std::max({std::abs(initial), std::abs(peak), std::abs(sustain), std::abs(end), 1e-6});
  if (std::abs(dp) <= same && std::abs(ds) <= same) {
    if (std::abs(di) > same) f.shape = EnvelopeFit::Shape::Fall, f.span = di, f.sustain = 0.0;
    return f;
  }
  if (std::abs(dp) <= same || ds / dp > 1.0 + 1e-3) {
    f.shape = EnvelopeFit::Shape::Rise;
    f.span = ds;
    f.exact = false;
    return f;
  }
  f.span = dp;
  f.sustain = std::clamp(ds / dp, 0.0, 1.0);
  f.atPeak = std::abs(di) > same && std::abs(initial - peak) <= same;
  // (An amplitude that starts 20 dB under its peak instead of at nothing is not heard as another shape.)
  f.exact = ds / dp >= -1e-3 && (f.atPeak || std::abs(di) <= 0.1 * std::abs(dp));
  return f;
}

// ---- Live's Wavetable (importAls wavetableFrom) ------------------------------------------------------------------------
// The sources of its modulation matrix, by the index of their amounts (the order inferred from presets).
constexpr int kWavetableSources = 13;
constexpr const char* kWavetableSource[kWavetableSources] = {"Amp Env", "Env 2", "Env 3", "LFO 1", "LFO 2", "Velocity", "Note", "Pitch Bend",
                                                             "Pressure", "Mod Wheel", "Random", "Note Pitch Bend", "Slide"};
constexpr double kWavetableUnisonCents = 50.0;  // the outer voices at an Amount of 1. Measured (Classic, 2 voices): 100 · Amount apart
constexpr double kWavetableFold = 1.0 / 3.0;    // Live's whole Fold on ours (4 pi of ours). ASSUMED

// Its table "Basic Shapes", made here: a sine, a triangle, a saw and a square at 0, 1/3, 2/3 and 1 (the order of Live's
// documentation; the even spacing ASSUMED). The saw falls, so that its fundamental is in phase with the others'.
meta::WavetableData liveBasicShapes() {
  meta::WavetableData t;
  constexpr dsp::BasicCycle kShapes[] = {dsp::BasicCycle::Sine, dsp::BasicCycle::Triangle, dsp::BasicCycle::Saw, dsp::BasicCycle::Square};
  for (size_t i = 0; i < std::size(kShapes); ++i) {
    const auto cycle = dsp::basicCycle(kShapes[i]);
    meta::WavetableKeyframe k;
    k.position = static_cast<float>(i) / 3.0f;
    k.cycle.assign(cycle.span().begin(), cycle.span().end());
    if (kShapes[i] == dsp::BasicCycle::Saw)
      for (float& x : k.cycle) x = -x;
    t.keyframes.push_back(std::move(k));
  }
  t.gaps.assign(t.keyframes.size() - 1, dsp::GapMode::Spectral);
  t.name = "Sine Triangle Saw Square";
  return t;
}
// The table for Live's `name`: Basic Shapes, or else the factory table of ours nearest to it by its name (`instead`: which).
meta::WavetableData tableFor(const std::string& name, std::string& instead) {
  if (name.empty() || name == "Basic Shapes") return liveBasicShapes();
  constexpr std::pair<std::string_view, std::string_view> kNearest[] = {
      {"Dirt", "Noise"},       {"Noise", "Noise"},       {"Sine", "Soft Build"},        {"Saw", "Saw Build"}, {"Square", "Pulse Width"},
      {"Pulse", "Pulse Width"}, {"Formant", "Formant Shift"}, {"Vowel", "Vowels"}, {"Bell", "Bell"},     {"Harmonic", "Saw Build"}};
  for (const auto& [word, ours] : kNearest)
    if (name.find(word) != std::string::npos)
      if (const size_t i = meta::wavetableFactoryIndex(ours); i < meta::wavetableFactory().size()) {
        instead = std::string(ours);
        return meta::wavetableFactoryData(i);
      }
  meta::WavetableData t = liveBasicShapes();
  instead = t.name;
  return t;
}

// ---- What a mapped device has in Live and ours has not ------------------------------------------------------------------
// One of Live's parameters and the value at which it does nothing ours does not do too. Off it, automated or on a macro it
// is a loss, and `what` is named in the report.
struct AlsLoss {
  const char* path;
  double rest;
  const char* what;
};
// `at` is put before every path of the table.
void namedLosses(const AlsDevice& d, const std::string& at, std::span<const AlsLoss> table, std::set<std::string>& lost) {
  for (const AlsLoss& l : table) {
    const std::string path = at + l.path;
    if (std::abs(d.param(path, l.rest) - l.rest) > 1e-3 || d.automation.count(path) != 0 || d.macroMaps.count(path) != 0) lost.insert(l.what);
  }
}
constexpr AlsLoss kOperatorLosses[] = {
    // (Live's default: what it does there was not measured, and is not named.)
    {"Globals/Tone", 0.7, "Tone away from its default"},
    // (Ours is set for each MIDI input, 2 semitones at first; only a bend played live is concerned.)
    {"Globals/PitchBendRange", 2.0, "the device's own pitch-bend range"},
    {"Globals/Panorama", 0.0, "Pan"},
    {"Globals/PanoramaKeyScale", 0.0, "a pan by key or at random"},
    {"Globals/PanoramaRndScale", 0.0, "a pan by key or at random"},
    {"EnvScale/EnvTime", 0.0, "the time of all envelopes"},
    {"EnvScale/EnvTimeKeyScale", 0.0, "envelope times by key"},
    {"Shaper/Type", 0.0, "the shaper"},
    {"MidiCtrl/Routed", 0.0, "the modulation by key, velocity and controllers of its MIDI page"},
};
constexpr AlsLoss kOperatorOscillatorLosses[] = {
    {"KeyScale", 0.0, "a level by key"},
    {"Feedback", 0.0, "feedback"},
    {"Retrigger", 1.0, "an oscillator that runs on between notes (Retrigger off)"},
    {"Tune/VelCoarseScale", 0.0, "a frequency by velocity"},
};
constexpr AlsLoss kOperatorEnvelopeLosses[] = {
    {"AttackSlope", 0.0, "envelope slopes away from their default"},
    {"DecaySlope", 1.0, "envelope slopes away from their default"},
    {"ReleaseSlope", 1.0, "envelope slopes away from their default"},
    {"LoopMode", 0.0, "envelope loops"},
    {"TimeVelScale", 0.0, "envelope times by velocity"},
};
constexpr AlsLoss kOperatorFilterLosses[] = {
    {"Filter/FrequencyVelScale", 0.0, "a cutoff by velocity"},
    {"Filter/Drive", 0.0, "the filter's drive"},
    {"Filter/CircuitLpHp", 0.0, "the filter's circuit (ours is clean)"},
    {"Filter/CircuitBpNoMo", 0.0, "the filter's circuit (ours is clean)"},
};
constexpr AlsLoss kWavetableLosses[] = {
    {"Voice_Modulators_TimeScale", 0.0, "the time of all modulators"},
    {"Voice_Modulators_Amount", 1.0, "the amount of all modulators"},
    {"Voice_Modulators_AmpEnvelope_Slopes_Attack", 0.0, "envelope slopes away from their default"},
    {"Voice_Modulators_AmpEnvelope_Slopes_Decay", 0.5, "envelope slopes away from their default"},
    {"Voice_Modulators_AmpEnvelope_Slopes_Release", 0.5, "envelope slopes away from their default"},
    {"Voice_Modulators_AmpEnvelope_LoopMode", 0.0, "envelope loops"},
};
constexpr AlsLoss kWavetableFilterLosses[] = {  // (after "Voice_Filter1_")
    {"CircuitLpHp", 0.0, "the filter's circuit (ours is clean)"},
    {"CircuitBpNoMo", 0.0, "the filter's circuit (ours is clean)"},
    {"Drive", 0.0, "the filter's drive"},
};
constexpr AlsLoss kWavetableLfoLosses[] = {  // (after "Voice_Modulators_Lfo1_", for an LFO that moves something)
    {"Shape_Shaping", 0.0, "the shaping of an LFO"},
    {"Shape_PhaseOffset", 0.0, "the phase offset of an LFO"},
    {"Time_AttackTime", 0.0, "the attack of an LFO"},
    {"Time_Sync", 0.0, "the beat rate of an LFO (its rate in Hz instead)"},
    {"Retrigger", 1.0, "an LFO that runs on between notes"},
};
constexpr AlsLoss kMultibandLosses[] = {
    {"SideChain/OnOff", 0.0, "its sidechain (the bands hear their own sound)"},
    {"SideListen", 0.0, "listening to the sidechain"},
};
constexpr AlsLoss kAutoFilterLosses[] = {
    {"Filter_Circuit", 0.0, "the filter's circuit (ours is clean)"},
    {"Output", 1.0, "the output's gain"},
    {"SoftClipOn", 0.0, "the output's soft clip"},
    {"SideChainListen", 0.0, "listening to the sidechain"},
};
constexpr AlsLoss kAutoFilterLfoLosses[] = {  // (when the LFO moves the filter)
    {"Lfo_Morph", 0.0, "the LFO's morph"},
    {"Lfo_QuantizationMode", 0.0, "the LFO's steps"},
};
constexpr AlsLoss kAutoFilterEnvelopeLosses[] = {  // (when the envelope does)
    {"Envelope_SahOn", 0.0, "the envelope's sample and hold"},
    {"Envelope_HoldOn", 0.0, "the envelope's hold"},
    {"InternalSideChainGain", 1.0, "the gain of what the envelope follows"},
};

void rangeOf(pugi::xml_node r, int32_t& lo, int32_t& hi, int32_t& fadeLo, int32_t& fadeHi) {
  if (!r) return;
  lo = static_cast<int32_t>(val(r, "Min", lo));
  hi = static_cast<int32_t>(val(r, "Max", hi));
  fadeLo = static_cast<int32_t>(val(r, "CrossfadeMin", lo));
  fadeHi = static_cast<int32_t>(val(r, "CrossfadeMax", hi));
}

// Whether a plug-in's parameter of this name is its dry / wet (0 all dry, 1 all wet).
bool isDryWetName(const std::string& name) {
  std::string s;
  for (const char c : name)
    if (c != ' ' && c != '/' && c != '-' && c != '_') s += static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
  return s == "mix" || s == "wet" || s == "drywet" || s == "wetdry" || s == "drywetmix" || s == "wetmix";
}

AlsDevice deviceOf(pugi::xml_node n, const Envelopes& envs, int depth);

AlsChain chainOf(pugi::xml_node b, const Envelopes& envs, int depth) {
  AlsChain c;
  c.name = trackName(b);
  for (pugi::xml_node dc : b.child("DeviceChain").children())  // MidiToAudio- / AudioToAudio- / MidiToMidiDeviceChain
    for (pugi::xml_node d : dc.child("Devices").children()) c.devices.push_back(deviceOf(d, envs, depth + 1));
  const pugi::xml_node mixer = b.child("MixerDevice");
  c.volume = val(mixer.child("Volume"), "Manual", 1.0);
  c.pan = val(mixer.child("Panorama"), "Manual", 0.0);
  c.on = valBool(mixer.child("Speaker"), "Manual", true);
  c.solo = valBool(b, "IsSoloed");
  if (const pugi::xml_node info = b.child("BranchInfo")) {
    const int32_t rn = static_cast<int32_t>(val(info, "ReceivingNote", -1));
    c.key = rn > 0 && rn <= 128 ? 128 - rn : -1;
    c.choke = static_cast<int32_t>(val(info, "ChokeGroup", 0));
  }
  rangeOf(b.child("ZoneSettings").child("KeyRange"), c.keyMin, c.keyMax, c.keyFadeMin, c.keyFadeMax);
  rangeOf(b.child("ZoneSettings").child("VelocityRange"), c.velMin, c.velMax, c.velFadeMin, c.velFadeMax);
  rangeOf(b.child("BranchSelectorRange"), c.selMin, c.selMax, c.selFadeMin, c.selFadeMax);
  return c;
}

AlsDevice deviceOf(pugi::xml_node n, const Envelopes& envs, int depth) {
  AlsDevice d;
  d.name = n.name();
  d.userName = valStr(n, "UserName");
  readParams(n, {}, 0, envs, d);
  d.on = d.param("On", 1.0) >= 0.5;
  // A Simpler's / Sampler's voices (an index into Live's menu) and playback mode are plain values, not parameters.
  for (const char* f : {"NumVoices", "PlaybackMode"})
    if (const pugi::xml_attribute v = n.child("Globals").child(f).attribute("Value")) d.params[std::string("Globals/") + f] = v.as_double();
  // So are an EQ Eight's Mode (0 Stereo, 1 L/R, 2 M/S) and whether a Utility's gain is the old one in dB.
  if (d.name == "Eq8") d.params["Mode"] = val(n, "Mode");
  if (d.name == "StereoGain") d.params["LegacyMode"] = valBool(n, "LegacyMode") ? 1.0 : 0.0;
  // And the partials of an Operator oscillator whose wave is the user's.
  if (d.name == "Operator")
    for (int i = 0; i < 4; ++i) {
      const std::string o = "Operator." + std::to_string(i);
      if (d.param(o + "/WaveForm", 0.0) != kOperatorUserWave) continue;
      const pugi::xml_node u = n.child(o.c_str()).child("UserHarmonics");
      for (int k = 0; k < kOperatorPartials; ++k)
        if (const double a = val(u, ("Harmonics." + std::to_string(k)).c_str()); a != 0.0)
          d.params[o + "/UserHarmonics/" + std::to_string(k)] = a;
      d.params[o + "/UserHarmonics/ExpansionMode"] = val(u, "ExpansionMode");
      d.params[o + "/UserHarmonics/Normalize"] = valBool(u, "Normalize", true) ? 1.0 : 0.0;
    }
  // Whether its MIDI page sends anything anywhere (the key, the velocity, a controller: two targets each).
  if (d.name == "Operator")
    for (pugi::xml_node group : n.child("MidiCtrl").children())
      for (pugi::xml_node to : group.children())
        if (val(to, "Amount") != 0.0 && val(to, "Connection") != 0.0) d.params["MidiCtrl/Routed"] = 1.0;
  // A Wavetable's menus and its modulation matrix.
  if (d.name == "InstrumentVector") {
    for (const char* f : {"Voice_Oscillator1_Effects_EffectMode", "Voice_Oscillator2_Effects_EffectMode", "Voice_Global_FilterRouting",
                          "Voice_Unison_Mode", "Voice_Unison_VoiceCount", "MonoPoly", "PolyVoices"})
      if (const pugi::xml_attribute v = n.child(f).attribute("Value")) d.params[f] = v.as_double();
    d.tables = {valStr(n, "SpriteName1"), valStr(n, "SpriteName2")};
    if (n.child("UserSprite1").child("Value").first_child()) d.tables[0] = "of the user's";
    if (n.child("UserSprite2").child("Value").first_child()) d.tables[1] = "of the user's";
    for (pugi::xml_node to : n.child("ModulationConnections").children())
      for (int k = 0; k < kWavetableSources; ++k)
        if (const double a = val(to, ("ModulationAmounts." + std::to_string(k)).c_str()); a != 0.0)
          d.params["Matrix/" + valStr(to, "TargetName") + "/" + std::to_string(k)] = a;
  }
  // A Multiband Dynamics' switches that no envelope moves: which splits it makes, the soloed bands.
  if (d.name == "MultibandDynamics") {
    for (const char* f : {"SplitLowMidOn", "SplitMidHighOn"}) d.params[f] = valBool(n, f, true) ? 1.0 : 0.0;
    for (const char* f : {"SoloLow", "SoloMid", "SoloHigh", "SideListen"}) d.params[f] = valBool(n, f) ? 1.0 : 0.0;
  }
  if (d.name == "AutoFilter2") {
    d.params["SideChainListen"] = valBool(n, "SideChainListen") ? 1.0 : 0.0;
    d.params["InternalSideChainGain"] = val(n, "InternalSideChainGain", 1.0);
  }
  if (const pugi::xml_node side = n.child("SideChain"); side && d.param("SideChain/OnOff", 0.0) >= 0.5) {
    const pugi::xml_node from = side.child("RoutedInput").child("Routable");
    constexpr std::string_view kTrack = "AudioIn/Track.";
    if (const std::string target = valStr(from, "Target"); target.rfind(kTrack, 0) == 0) {
      const char* first = target.data() + kTrack.size();
      const char* last = target.data() + target.size();
      if (int32_t id = -1; std::from_chars(first, last, id).ec == std::errc{} && id >= 0) {
        d.sidechainTrack = id;
        d.sidechainPreFx = target.find("/PreFx") != std::string::npos;
        d.sidechainName = valStr(from, "UpperDisplayString");
      }
    }
  }
  if (depth < 8)  // racks inside racks: eight deep at most
    for (pugi::xml_node b : n.child("Branches").children()) d.chains.push_back(chainOf(b, envs, depth));
  for (pugi::xml_node b : n.child("ReturnBranches").children()) (void)b, ++d.returnChains;
  for (int k = 0; k < 16; ++k) {
    const pugi::xml_node m = n.child(("MacroDisplayNames." + std::to_string(k)).c_str());
    if (!m) break;
    d.macroNames.push_back(m.attribute("Value").as_string());
  }
  for (pugi::xml_node p : n.child("Player").child("MultiSampleMap").child("SampleParts").children("MultiSamplePart")) {
    AlsSamplePart s;
    s.name = valStr(p, "Name");
    fileRefOf(p.child("SampleRef").child("FileRef"), s.path, s.relativePath);
    rangeOf(p.child("KeyRange"), s.keyMin, s.keyMax, s.keyFadeMin, s.keyFadeMax);
    rangeOf(p.child("VelocityRange"), s.velMin, s.velMax, s.velFadeMin, s.velFadeMax);
    s.rootKey = static_cast<int32_t>(val(p, "RootKey", 60));
    s.detune = val(p, "Detune");
    s.volume = val(p, "Volume", 1.0);
    s.pan = val(p, "Panorama");
    s.start = val(p, "SampleStart");
    s.end = val(p, "SampleEnd");
    s.frames = val(p.child("SampleRef"), "DefaultDuration");
    s.rate = val(p.child("SampleRef"), "DefaultSampleRate");
    const pugi::xml_node loop = p.child("SustainLoop");
    s.loopMode = static_cast<int32_t>(val(loop, "Mode"));
    s.loopStart = val(loop, "Start");
    s.loopEnd = val(loop, "End");
    const pugi::xml_node wp = p.child("SampleWarpProperties");
    s.warped = valBool(wp, "IsWarped");
    s.warpMode = static_cast<int32_t>(val(wp, "WarpMode"));
    for (pugi::xml_node sp : p.child("SlicePoints").children("SlicePoint")) s.slices.push_back(sp.attribute("TimeInSeconds").as_double());
    d.parts.push_back(std::move(s));
  }
  if (const pugi::xml_node desc = n.child("PluginDesc")) {
    if (const pugi::xml_node v = desc.child("Vst3PluginInfo")) {
      d.pluginFormat = "vst3";
      d.pluginName = valStr(v, "Name");
      d.pluginUid = vst3Uid(v.child("Uid"));
      d.pluginInstrument = val(v, "DeviceType", 2.0) == 1.0;
      const pugi::xml_node preset = v.child("Preset").child("Vst3Preset");
      d.processorState = hexBytes(preset.child("ProcessorState").text().as_string());
      d.controllerState = hexBytes(preset.child("ControllerState").text().as_string());
    } else if (const pugi::xml_node v2 = desc.child("VstPluginInfo")) {
      d.pluginFormat = "vst2";
      d.pluginName = valStr(v2, "PlugName");
      d.pluginInstrument = val(v2, "Category") == 2.0;  // (the VST2 SDK's kPlugCategSynth)
    } else if (const pugi::xml_node au = desc.child("AuPluginInfo")) {
      d.pluginFormat = "au";
      d.pluginName = valStr(au, "Name");
    }
    d.pluginUsesTuning = valBool(n, "MpePitchBendUsesTuning", true);
    for (pugi::xml_node fp : n.child("ParameterList").children("PluginFloatParameter")) {
      if (!d.pluginWet && isDryWetName(valStr(fp, "ParameterName")))
        if (const pugi::xml_node now = fp.child("ParameterValue").child("Manual")) {
          d.pluginWet = now.attribute("Value").as_double();
          for (const AlsPoint& q : pointsOf(fp.child("ParameterValue"), envs)) d.pluginWet = std::min(*d.pluginWet, q.value);
        }
      const int64_t id = static_cast<int64_t>(val(fp, "ParameterId", -1));
      if (id < 0) continue;
      if (std::vector<AlsPoint> pts = pointsOf(fp.child("ParameterValue"), envs); !pts.empty())
        d.pluginAutomation[static_cast<uint32_t>(id)] = std::move(pts);
    }
  }
  return d;
}

// Whether a device of Live's makes sound from notes (a MIDI track's or an Instrument Rack chain's instrument), by its
// element's name: what is silent without it is named in the report.
bool playsNotes(const AlsDevice& d) {
  if (d.name == "PluginDevice" || d.name == "AuPluginDevice") return d.pluginInstrument;
  static constexpr std::string_view kNames[] = {"Operator",       "InstrumentVector", "Collision",       "UltraAnalog",
                                                "StringStudio",   "LoungeLizard",     "InstrumentMeld",  "Drift",
                                                "OriginalSimpler", "MultiSampler",    "DrumGroupDevice", "InstrumentGroupDevice",
                                                "MxDeviceInstrument"};
  return std::find(std::begin(kNames), std::end(kNames), d.name) != std::end(kNames);
}

AlsClip clipOf(pugi::xml_node c, bool audio) {
  AlsClip k;
  k.audio = audio;
  k.start = val(c, "CurrentStart", c.attribute("Time").as_double());
  k.end = val(c, "CurrentEnd", k.start + 4.0);
  const pugi::xml_node loop = c.child("Loop");
  k.loopStart = val(loop, "LoopStart");
  k.loopEnd = val(loop, "LoopEnd", k.loopStart + (k.end - k.start));
  k.startRelative = val(loop, "StartRelative");
  k.loopOn = valBool(loop, "LoopOn");
  k.name = valStr(c, "Name");
  k.colour = colourOf(c);
  k.disabled = valBool(c, "Disabled");
  if (!audio) {
    for (pugi::xml_node kt : c.child("Notes").child("KeyTracks").children("KeyTrack")) {
      const int32_t key = static_cast<int32_t>(val(kt, "MidiKey", 60));
      for (pugi::xml_node ev : kt.child("Notes").children("MidiNoteEvent")) {
        AlsNote n;
        n.key = key;
        n.time = ev.attribute("Time").as_double();
        n.duration = ev.attribute("Duration").as_double(0.25);
        n.velocity = ev.attribute("Velocity").as_float(100.0f);
        n.offVelocity = ev.attribute("OffVelocity").as_float(64.0f);
        n.probability = ev.attribute("Probability").as_float(1.0f);
        n.velocityDeviation = ev.attribute("VelocityDeviation").as_float(0.0f);
        n.enabled = std::string(ev.attribute("IsEnabled").as_string("true")) != "false";
        k.notes.push_back(n);
      }
    }
    return k;
  }
  fileRefOf(c.child("SampleRef").child("FileRef"), k.path, k.relativePath);
  k.warped = valBool(c, "IsWarped", true);
  k.warpMode = static_cast<int32_t>(val(c, "WarpMode"));
  for (pugi::xml_node m : c.child("WarpMarkers").children("WarpMarker"))
    k.markers.push_back({m.attribute("SecTime").as_double(), m.attribute("BeatTime").as_double()});
  k.gain = val(c, "SampleVolume", 1.0);
  k.pitchCoarse = val(c, "PitchCoarse");
  k.pitchFine = val(c, "PitchFine");
  const pugi::xml_node fades = c.child("Fades");
  k.fadeIn = val(fades, "FadeInLength");
  k.fadeOut = val(fades, "FadeOutLength");
  k.reversed = valBool(c, "IsReversed");
  return k;
}

AlsTrack trackOf(pugi::xml_node t, AlsTrack::Kind kind) {
  AlsTrack a;
  a.kind = kind;
  a.id = t.attribute("Id").as_int(-1);
  a.groupId = static_cast<int32_t>(val(t, "TrackGroupId", -1));
  a.name = trackName(t);
  a.colour = colourOf(t);
  const Envelopes envs = envelopesOf(t);
  const pugi::xml_node chain = t.child("DeviceChain");
  const pugi::xml_node mixer = chain.child("Mixer");
  a.volume = val(mixer.child("Volume"), "Manual", 1.0);
  a.pan = val(mixer.child("Pan"), "Manual", 0.0);
  a.on = valBool(mixer.child("Speaker"), "Manual", true);
  a.solo = valBool(mixer, "SoloSink", false);
  for (pugi::xml_node s : mixer.child("Sends").children("TrackSendHolder")) a.sends.push_back(val(s.child("Send"), "Manual", 0.0));
  a.volumeEnv = pointsOf(mixer.child("Volume"), envs);
  a.panEnv = pointsOf(mixer.child("Pan"), envs);
  const uint32_t mixerEnvs = (a.volumeEnv.empty() ? 0u : 1u) + (a.panEnv.empty() ? 0u : 1u);
  const uint32_t all = envelopeCount(envs);
  a.otherEnvelopes = all > mixerEnvs ? all - mixerEnvs : 0;
  const pugi::xml_node seq = chain.child("MainSequencer");
  for (pugi::xml_node c : seq.child("ClipTimeable").child("ArrangerAutomation").child("Events").children()) {
    const std::string n = c.name();
    if (n == "MidiClip" || n == "AudioClip") a.clips.push_back(clipOf(c, n == "AudioClip"));
  }
  for (pugi::xml_node c : seq.child("Sample").child("ArrangerAutomation").child("Events").children("AudioClip"))
    a.clips.push_back(clipOf(c, true));
  for (pugi::xml_node slot : seq.child("ClipSlotList").children("ClipSlot"))
    if (pugi::xml_node v = slot.child("ClipSlot").child("Value"); v && v.first_child()) ++a.sessionClips;
  for (pugi::xml_node d : chain.child("DeviceChain").child("Devices").children()) a.devices.push_back(deviceOf(d, envs, 0));
  return a;
}

// The set's tuning system; nullopt: it has none (or one no pitch can be read from).
std::optional<AlsTuning> tuningOf(pugi::xml_node live) {
  const pugi::xml_node n = live.child("TuningSystems").child("TuningSystem");
  if (!n) return std::nullopt;
  auto ratioOf = [](pugi::xml_node holder) -> std::optional<tuning::Rational> {
    const pugi::xml_node r = holder.child("Value").child("TuningRatio");
    if (!r) return std::nullopt;
    const std::optional<tuning::Rational> q = tuning::Rational::tryMake(r.child("Numerator").attribute("Value").as_llong(),
                                                                        r.child("Denominator").attribute("Value").as_llong());
    return q && q->isPositive() ? q : std::nullopt;
  };
  AlsTuning t;
  t.name = valStr(n, "TuningSystemName");
  for (pugi::xml_node k : n.child("NoteTunings").children("NoteTuning")) {
    t.cents.push_back(val(k, "Cents"));
    t.ratios.push_back(ratioOf(k.child("TuningRatio")));
  }
  t.octaveCents = val(n, "PseudoOctaveInCents", 1200.0);
  t.octaveRatio = ratioOf(n.child("PseudoOctaveAsRatio"));
  const auto notes = static_cast<int32_t>(std::min<size_t>(t.cents.size(), 1024));
  if (notes < 1 || t.cents.size() > 1024 || !(t.octaveCents > 0.0) || !std::isfinite(t.octaveCents)) return std::nullopt;
  if (!std::all_of(t.cents.begin(), t.cents.end(), [](double c) { return std::isfinite(c); })) return std::nullopt;
  const pugi::xml_node ref = n.child("ReferencePitch"), range = n.child("AllowedNoteRange");
  t.referenceHz = val(ref, "FrequencyInHz");
  if (!ref || !range || !(t.referenceHz > 0.0) || !std::isfinite(t.referenceHz)) return std::nullopt;
  auto whole = [](pugi::xml_node of, const char* name) { return static_cast<int32_t>(std::clamp(std::lround(val(of, name)), -1024L, 1024L)); };
  t.referenceIndex = std::clamp(whole(ref, "NoteIndexWithinOctave"), 0, notes - 1);
  t.firstKey = notes * (whole(ref, "Octave") - whole(range, "MinOctave")) - whole(range, "MinNoteIndexWithinOctave");
  return t;
}

}  // namespace

double AlsTuning::keyHz(int32_t key) const noexcept {
  const auto n = static_cast<int32_t>(cents.size());
  const int32_t d = key - firstKey, octave = d >= 0 ? d / n : -((n - 1 - d) / n);
  const double up = octave * octaveCents + cents[static_cast<size_t>(d - octave * n)] - cents[static_cast<size_t>(referenceIndex)];
  return referenceHz * std::exp2(up / 1200.0);
}

double AlsDevice::param(std::string_view path, double fallback) const {
  const auto it = params.find(std::string(path));
  return it != params.end() && std::isfinite(it->second) ? it->second : fallback;
}

Result<AlsSet> parseAls(std::span<const uint8_t> bytes) {
  Result<std::string> xml = inflateAls(bytes);
  if (!xml) return std::move(xml).error();
  pugi::xml_document doc;
  const pugi::xml_parse_result r = doc.load_buffer_inplace(xml->data(), xml->size());
  if (!r) return Error{ErrorCode::InvalidArgument, std::string("not an Ableton Live Set (") + r.description() + ")", {}};
  const pugi::xml_node root = doc.child("Ableton");
  const pugi::xml_node live = root.child("LiveSet");
  if (!live) return Error{ErrorCode::InvalidArgument, "not an Ableton Live Set", {}};
  AlsSet s;
  s.creator = root.attribute("Creator").as_string();
  for (pugi::xml_node t : live.child("Tracks").children()) {
    const std::string n = t.name();
    if (n == "MidiTrack") s.tracks.push_back(trackOf(t, AlsTrack::Kind::Midi));
    else if (n == "AudioTrack") s.tracks.push_back(trackOf(t, AlsTrack::Kind::Audio));
    else if (n == "GroupTrack") s.tracks.push_back(trackOf(t, AlsTrack::Kind::Group));
    else if (n == "ReturnTrack") s.tracks.push_back(trackOf(t, AlsTrack::Kind::Return));
  }
  pugi::xml_node master = live.child("MasterTrack");
  if (!master) master = live.child("MainTrack");  // Live 12
  if (master) {
    s.master = trackOf(master, AlsTrack::Kind::Master);
    const Envelopes envs = envelopesOf(master);
    const pugi::xml_node mixer = master.child("DeviceChain").child("Mixer");
    s.tempo = val(mixer.child("Tempo"), "Manual", 120.0);
    s.tempoEnv = pointsOf(mixer.child("Tempo"), envs);
    const double sig = val(mixer.child("TimeSignature"), "Manual", 201.0);
    s.signatures = pointsOf(mixer.child("TimeSignature"), envs);
    if (s.signatures.empty() || s.signatures.front().time > 0.0) s.signatures.insert(s.signatures.begin(), AlsPoint{0.0, sig});
    // (the master's envelopes counted for the report: tempo and signature are imported, the rest not)
    const uint32_t imported = (s.tempoEnv.empty() ? 0u : 1u) + (s.signatures.size() > 1 ? 1u : 0u) + (s.master.volumeEnv.empty() ? 0u : 1u) +
                              (s.master.panEnv.empty() ? 0u : 1u);
    const uint32_t all = envelopeCount(envs);
    s.master.otherEnvelopes = all > imported ? all - imported : 0;
  }
  for (pugi::xml_node l : live.child("Locators").child("Locators").children("Locator"))
    s.locators.push_back({val(l, "Time"), valStr(l, "Name")});
  for (pugi::xml_node pre : live.child("SendsPre").children("SendPreBool"))
    s.sendsPre.push_back(std::string_view(pre.attribute("Value").as_string()) == "true");
  s.tuning = tuningOf(live);
  const pugi::xml_node tr = live.child("Transport");
  s.loopOn = valBool(tr, "LoopOn");
  s.loopStart = val(tr, "LoopStart");
  s.loopLength = val(tr, "LoopLength", 16.0);
  return s;
}

Colour alsColour(int32_t index) noexcept {
  // Live's clip / track palette: 5 rows of 14.
  static constexpr uint32_t kPalette[70] = {
      0xFF94A6, 0xFFA529, 0xCC9927, 0xF7F47C, 0xBFFB00, 0x1AFF2F, 0x25FFA8, 0x5CFFE8, 0x8BC5FF, 0x5480E4, 0x92A7FF, 0xD86CE4, 0xE553A0, 0xFFFFFF,
      0xFF3636, 0xF66C03, 0x99724B, 0xFFF034, 0x87FF67, 0x3DC300, 0x00BFAF, 0x19E9FF, 0x10A4EE, 0x007DC0, 0x886CE4, 0xB677C6, 0xFF39D4, 0xD0D0D0,
      0xE2675A, 0xFFA374, 0xD3AD71, 0xEDFFAE, 0xD2E498, 0xBAD074, 0x9BC48D, 0xD4FDE1, 0xCDF1F8, 0xB9C1E3, 0xCDBBE4, 0xAE98E5, 0xE5DCE1, 0xA9A9A9,
      0xC6928B, 0xB78256, 0x99836A, 0xBFBA69, 0xA6BE00, 0x7DB04D, 0x88C2BA, 0x9BB3C4, 0x85A5C2, 0x8393CC, 0xA595B5, 0xBF9FBE, 0xBC7196, 0x7B7B7B,
      0xAF3333, 0xA95131, 0x724F41, 0xDBC300, 0x85961F, 0x539F31, 0x0A9C8E, 0x236384, 0x1A2F96, 0x2F52A2, 0x624BAD, 0xA34BAD, 0xCC2E6E, 0x3C3C3C};
  return index >= 0 && index < 70 ? Colour{kPalette[index]} : Colour{0x808080};
}

namespace ops {

using namespace detail;

namespace {

// Live's tuning as ours, its keys where Live has them. Equal steps: an EDO whose degree 0 is key 60 (ours count from there);
// anything else: a scale on Live's note 0, with the keyboard mapping that puts it on Live's key.
Result<TuningDef> tuningDefOf(const AlsTuning& t) {
  constexpr double kSameCents = 1e-3;
  const size_t n = t.cents.size();
  const double step = t.octaveCents / static_cast<double>(n);
  bool equal = true;
  for (size_t i = 0; i < n; ++i) equal = equal && std::abs(t.cents[i] - t.cents[0] - static_cast<double>(i) * step) < kSameCents;
  const bool ratio = t.octaveRatio && std::abs(tuning::ScalaPitch::fromRatio(*t.octaveRatio).cents - t.octaveCents) < kSameCents;
  if (equal) {
    Result<tuning::Edo> edo = ratio ? tuning::Edo::make(static_cast<uint32_t>(n), *t.octaveRatio)
                                     : tuning::Edo::makeCents(static_cast<uint32_t>(n), t.octaveCents);
    if (!edo) return std::move(edo).error();
    TuningDef d;
    d.system = *edo;
    d.referenceHz = t.keyHz(60);
    if (Result<tuning::Tuning> built = buildTuning(d); !built) return std::move(built).error();
    return d;
  }
  tuning::ScalaScale s;
  s.description = t.name;
  for (size_t i = 1; i < n; ++i) {
    const std::optional<tuning::Rational>& r = t.ratios[i];
    const double c = t.cents[i] - t.cents[0];
    const bool exact = r && std::abs(tuning::ScalaPitch::fromRatio(*r).cents - c) < kSameCents;
    s.pitches.push_back(exact ? tuning::ScalaPitch::fromRatio(*r) : tuning::ScalaPitch::fromCents(c));
  }
  s.pitches.push_back(ratio ? tuning::ScalaPitch::fromRatio(*t.octaveRatio) : tuning::ScalaPitch::fromCents(t.octaveCents));
  // (The mapping's reference key is one of the 128.)
  const int32_t live = t.firstKey + t.referenceIndex, key = live >= 0 && live <= 127 ? live : 60;
  return makeScaleDef(std::move(s), tuning::KeyboardMapping::linear(t.firstKey, key, t.keyHz(key)));
}

Ticks beatTicks(double beats) { return static_cast<Ticks>(std::llround(beats * static_cast<double>(kPpq))); }

// AQ.21 (audit document-10): the set's tempo as our points. Events at one time are a jump in Live: the segment before them
// arrives at the first, the one after them leaves from the last. (The first was dropped, so a flat stretch up to a jump
// became a ramp to the new tempo.)
std::vector<TempoPoint> tempoPointsOf(const AlsSet& set) {
  auto bpm = [](double v) { return std::clamp(v, kMinBpm, kMaxBpm); };
  const std::vector<AlsPoint>& env = set.tempoEnv;
  if (env.empty()) return {{0, bpm(set.tempo), TempoCurve::Step}};
  auto tick = [&](size_t i) { return std::max<Ticks>(0, beatTicks(env[i].time)); };
  std::vector<TempoPoint> out;
  if (tick(0) > 0) out.push_back({0, bpm(env.front().value), TempoCurve::Step});
  for (size_t i = 0; i < env.size();) {
    size_t last = i;
    while (last + 1 < env.size() && tick(last + 1) <= tick(i)) ++last;
    const double arrives = bpm(env[i].value), leaves = bpm(env[last].value);
    if (!out.empty() && out.back().bpm != arrives) {
      out.back().curve = TempoCurve::Linear;
      if (arrives != leaves && tick(i) - 1 > out.back().tick) out.push_back({tick(i) - 1, arrives, TempoCurve::Step});  // the ramp's end
    }
    out.push_back({tick(i), leaves, TempoCurve::Step});
    i = last + 1;
  }
  return out;
}
float gainDb(double linear, float floor = kMinVolumeDb, float ceil = kMaxVolumeDb) {
  if (!(linear > 0.0)) return floor;
  return static_cast<float>(std::clamp(20.0 * std::log10(linear), static_cast<double>(floor), static_cast<double>(ceil)));
}

// Where the clips' samples are on this disk: the absolute path, else relative to the .als, else by name in its Samples
// folder (walked once, at the first sample that needs it). Empty: not found. Each sample is looked for once, a missing
// one too: asking a server that is gone for every clip of it takes seconds each time.
class SampleFinder {
public:
  explicit SampleFinder(const std::string& alsDir) : dir_(pathFromUtf8(alsDir)) {}
  const std::string& find(const std::string& path, const std::string& relativePath) {
    const auto [it, fresh] = asked_.try_emplace(std::pair(path, relativePath));
    if (fresh) it->second = search(path, relativePath);
    return it->second;
  }

private:
  std::string search(const std::string& path, const std::string& relativePath) {
    std::error_code ec;
    auto exists = [&](const fs::path& p) { return !p.empty() && fs::is_regular_file(p, ec); };
    if (!path.empty()) {
      const fs::path p = pathFromUtf8(path);
      if (exists(p)) return utf8Of(p);
    }
    if (dir_.empty()) return {};
    if (!relativePath.empty()) {
      const fs::path p = dir_ / pathFromUtf8(relativePath);
      if (exists(p)) return utf8Of(p.lexically_normal());
    }
    std::string name = relativePath.empty() ? path : relativePath;
    if (const size_t k = name.find_last_of("/\\"); k != std::string::npos) name = name.substr(k + 1);
    if (name.empty()) return {};
    if (!walked_) walk();
    const auto it = byName_.find(name);
    return it != byName_.end() ? it->second : std::string{};
  }
  void walk() {
    walked_ = true;
    std::error_code ec;
    if (!fs::is_directory(dir_ / "Samples", ec)) return;
    for (fs::recursive_directory_iterator it(dir_ / "Samples", ec), end; !ec && it != end; it.increment(ec))
      if (it->is_regular_file(ec)) byName_.emplace(utf8Of(it->path().filename()), utf8Of(it->path()));  // (the first of a name)
  }
  fs::path dir_;
  bool walked_ = false;
  std::unordered_map<std::string, std::string> byName_;
  std::map<std::pair<std::string, std::string>, std::string> asked_;
};

dsp::AudioWarp warpOf(const AlsClip& c) {
  if (!c.warped) return AudioWarp::Off;
  switch (c.warpMode) {
    case 1: return AudioWarp::Tones;
    case 2: return AudioWarp::Texture;
    case 3: return AudioWarp::RePitch;
    case 4: return AudioWarp::Complex;
    case 6: return AudioWarp::ComplexPro;
    default: return AudioWarp::Beats;
  }
}

}  // namespace

namespace {
std::string count(uint32_t n, const char* one, const char* many) { return std::to_string(n) + " " + (n == 1 ? one : many); }
}  // namespace

std::vector<uint8_t> vst3StateBlob(std::string_view uid, std::span<const uint8_t> processor, std::span<const uint8_t> controller) {
  std::vector<uint8_t> b;
  auto u32 = [&](size_t v) {
    for (int i = 0; i < 4; ++i) b.push_back(static_cast<uint8_t>(v >> (8 * i)));
  };
  const std::string id = "vst3:" + std::string(uid);
  b.insert(b.end(), {'P', 'Q', 'P', 'S'});
  u32(id.size());
  b.insert(b.end(), id.begin(), id.end());
  b.insert(b.end(), {'P', 'Q', 'V', '3'});
  u32(processor.size());
  b.insert(b.end(), processor.begin(), processor.end());
  u32(controller.size());
  b.insert(b.end(), controller.begin(), controller.end());
  return b;
}

std::vector<std::string> AlsImportReport::lines() const {
  std::vector<std::string> v;
  v.push_back(count(tracks, "track", "tracks") + " (" + count(groups, "group", "groups") + ", " + count(returns, "return", "returns") +
              "), " + count(midiClips, "MIDI clip", "MIDI clips") + " (" + count(notes, "note", "notes") + "), " +
              count(audioClips, "audio clip", "audio clips") + ", " + count(automationLanes, "automation lane", "automation lanes"));
  v.push_back(timingImported ? "Tempo, time signatures, locators and loop imported"
                             : "The set's tempo, time signatures, locators and loop were not applied (the project has clips)");
  if (!tuning.empty()) v.push_back("Tuning: " + tuning);
  if (sessionClips)
    v.push_back("Skipped " + count(sessionClips, "Session View clip", "Session View clips") + " (pqdaw has no Session View)");
  if (devices) v.push_back(count(devices, "device", "devices") + " imported (Live's devices as their pqdaw counterparts)");
  if (deviceAutomation)
    v.push_back(count(deviceAutomation, "device parameter envelope", "device parameter envelopes") + " imported as automation lanes");
  if (sidechains) v.push_back(count(sidechains, "sidechain", "sidechains") + " connected");
  if (macroMappings) v.push_back(count(macroMappings, "macro mapping", "macro mappings") + " imported");
  if (skippedMacroMappings)
    v.push_back("Skipped " + count(skippedMacroMappings, "macro mapping", "macro mappings") + " (the rack or the parameter is not ours)");
  for (const std::string& m : missingPlugins) v.push_back("Plug-in not installed (a placeholder in its place): " + m);
  if (!skippedDevices.empty()) {
    std::string s = "Devices not imported (no counterpart): ";
    for (size_t i = 0; i < skippedDevices.size(); ++i) s += (i ? ", " : "") + skippedDevices[i];
    v.push_back(s);
  }
  if (!missingInstruments.empty()) {
    std::string s = "Silent, the instrument was not imported: ";
    for (size_t i = 0; i < missingInstruments.size(); ++i) s += (i ? ", " : "") + missingInstruments[i];
    v.push_back(s);
  }
  if (skippedAutomation)
    v.push_back("Skipped " + count(skippedAutomation, "automation envelope", "automation envelopes") + " of other parameters");
  for (const std::string& m : missingSamples) v.push_back("Missing sample: " + m);
  for (const std::string& n : notes_) v.push_back(n);
  return v;
}

EditResult importAls(const Project& p, IdSource& ids, const AlsSet& set, const AlsImportOptions& opt, AlsImportReport* report) {
  Edit e = makeEdit("Import Ableton Set");
  AlsImportReport rep;
  Scratch sc(p);
  CurveTable curves;  // OPT H6: a module that comes a hundred times has its curves once
  auto take = [&](Command c) { return sc.push(std::move(c)); };
  auto takeAll = [&](EditResult& r) -> Status {
    if (!r) return std::move(r).error();
    std::vector<Command> commands = std::move(batchOf(*r).commands);
    for (Command& c : commands)
      if (AddDevice* add = std::get_if<AddDevice>(&c.v)) add->device = curves.shared(std::move(add->device));
    return sc.pushAll(std::move(commands));
  };

  // 0. Replace: the project's own tracks and returns go first.
  if (opt.replaceProject) {
    std::vector<TrackId> gone;
    for (const TrackPtr& t : p.tracks) gone.push_back(t->id);
    for (const TrackPtr& t : p.returns) gone.push_back(t->id);
    if (!gone.empty()) {
      EditResult d = deleteTracks(p, gone);
      PQ_DOC_TRY(takeAll(d));
    }
    if (p.locators)
      for (const Locator& l : *p.locators) PQ_DOC_TRY(take(RemoveLocator{l.id}));
  }

  // 1. Timing: the tempo map, the time signatures, the locators, the loop.
  const std::vector<TempoPoint> setTempo = tempoPointsOf(set);
  const Result<TempoMap> setClock = TempoMap::create(setTempo);
  if (!setClock) return setClock.error();
  rep.timingImported = opt.replaceProject || !projectHasClips(p);
  if (rep.timingImported) {
    PQ_DOC_TRY(take(SetTempoMap{setTempo}));
    // Signatures: each change on the bar line at or after it.
    std::vector<TimeSigChange> ch;
    double barStart = 0.0, beatsPerBar = 4.0;
    int64_t bar = 0;
    for (const AlsPoint& q : set.signatures) {
      const int32_t v = static_cast<int32_t>(std::lround(q.value));
      const int32_t num = v % 99 + 1, den = 1 << std::clamp(v / 99, 0, 8);
      const TimeSignature sig{num, den};
      if (!noteValueIsExact(den) || num < 1) {
        rep.notes_.push_back("A time signature " + std::to_string(num) + "/" + std::to_string(den) + " was skipped");
        continue;
      }
      if (!ch.empty()) {
        const int64_t k = static_cast<int64_t>(std::ceil((std::max(q.time, barStart) - barStart) / beatsPerBar - 1e-9));
        bar += k;
        barStart += static_cast<double>(k) * beatsPerBar;
        if (k == 0) {
          ch.back().sig = sig;
          beatsPerBar = num * 4.0 / den;
          continue;
        }
      }
      ch.push_back({bar, sig});
      beatsPerBar = num * 4.0 / den;
    }
    if (ch.empty()) ch.push_back({0, TimeSignature{}});
    PQ_DOC_TRY(take(SetTimeSignatures{std::move(ch)}));
    for (const AlsSet::Locator& l : set.locators) PQ_DOC_TRY(take(AddLocator{Locator{ids.locator(), std::max<Ticks>(0, beatTicks(l.time)), l.name}}));
    LoopRegion lr;
    lr.start = std::max<Ticks>(0, beatTicks(set.loopStart));
    lr.end = lr.start + std::max<Ticks>(1, beatTicks(set.loopLength));
    lr.enabled = set.loopOn;
    PQ_DOC_TRY(take(SetLoop{lr}));
  }

  // The tuning, before the notes: they take their degrees from it.
  const AlsTuning* tuned = nullptr;
  TuningId ownTuning;  // !replaceProject: what the imported tracks play in
  if (set.tuning) {
    Result<TuningDef> def = tuningDefOf(*set.tuning);
    if (!def) {
      rep.notes_.push_back("The set's tuning was not imported: " + def.error().message);
    } else {
      rep.tuning = set.tuning->name.empty() ? std::string("Live tuning") : set.tuning->name;
      const TuningId before = sc.snap->defaultTuning;
      EditResult add = addMainTuning(*sc.snap, ids, rep.tuning, std::move(*def), Colour{0x5E9BD6});
      PQ_DOC_TRY(takeAll(add));
      ownTuning = add->tunings.at(0);
      tuned = &*set.tuning;
      if (opt.replaceProject) {
        EditResult old = removeMainTuning(*sc.snap, before, ownTuning);
        PQ_DOC_TRY(takeAll(old));
      }
    }
  }
  // What Live's MIDI key sounds at.
  auto keyHz = [tuned](int32_t key) { return tuned != nullptr ? tuned->keyHz(key) : 440.0 * std::exp2((key - 69) / 12.0); };

  // 2. The tracks, in the set's order: groups first in their place, members moved into them; returns at the end.
  std::map<int32_t, TrackId> byLiveId;
  std::vector<std::pair<const AlsTrack*, TrackId>> made;
  std::vector<TrackId> returns;
  std::vector<DeviceId> defaults;  // the instrument each new MIDI track starts with (createTrack)
  TrackId after = opt.replaceProject ? TrackId{} : opt.after;
  std::map<std::string, uint32_t> devices;
  for (const AlsTrack& t : set.tracks) {
    TrackKind kind = TrackKind::Midi;
    switch (t.kind) {
      case AlsTrack::Kind::Audio: kind = TrackKind::Audio; break;
      case AlsTrack::Kind::Group: kind = TrackKind::Group; break;
      case AlsTrack::Kind::Return: kind = TrackKind::Return; break;
      default: break;
    }
    const auto parent = byLiveId.find(t.groupId);
    const bool nested = t.kind != AlsTrack::Kind::Return && t.groupId >= 0 && parent != byLiveId.end();
    EditResult c = createTrack(*sc.snap, ids, kind, nested || kind == TrackKind::Return ? TrackId{} : after, t.name,
                               t.colour >= 0 ? alsColour(t.colour) : freeTrackColour(*sc.snap, nested ? parent->second : after));
    PQ_DOC_TRY(takeAll(c));
    const TrackId id = c->tracks.at(0);
    if (kind == TrackKind::Midi)
      for (const DevicePtr& d : findTrackPtr(*sc.snap, id)->devices)
        if (!d->group.valid()) defaults.push_back(d->id);
    if (nested) PQ_DOC_TRY(take(MoveTrack{id, parent->second, kAppend}));
    else if (kind != TrackKind::Return) after = id;
    if (tuned != nullptr && !opt.replaceProject && !nested && kind != TrackKind::Return)  // (members have their group's)
      PQ_DOC_TRY(take(SetTrackTuning{id, TuningAssignment::mainTuning(ownTuning)}));
    byLiveId[t.id] = id;
    made.emplace_back(&t, id);
    if (kind == TrackKind::Return) {
      returns.push_back(id);
      ++rep.returns;
    } else {
      ++rep.tracks;
      if (kind == TrackKind::Group) ++rep.groups;
    }
    e.tracks.push_back(id);
    rep.sessionClips += t.sessionClips;
    rep.skippedAutomation += t.otherEnvelopes;
  }
  rep.skippedAutomation += set.master.otherEnvelopes;

  // 3. Mixer: volume, pan, mute, solo, sends; the master's volume and pan; volume / pan automation.
  auto mixer = [&](const AlsTrack& t, TrackId id, bool master) -> Status {
    PQ_DOC_TRY(take(SetTrackVolume{id, gainDb(t.volume)}));
    PQ_DOC_TRY(take(SetTrackPan{id, static_cast<float>(std::clamp(t.pan, -1.0, 1.0))}));
    if (!master) {
      if (!t.on) PQ_DOC_TRY(take(SetTrackMute{id, true}));
      if (t.solo) PQ_DOC_TRY(take(SetTrackSolo{id, true}));
      if (t.kind != AlsTrack::Kind::Return)
        for (size_t i = 0; i < t.sends.size() && i < returns.size(); ++i)
          if (t.sends[i] > 0.0) PQ_DOC_TRY(take(SetSendLevel{id, returns[i], gainDb(t.sends[i])}));
      constexpr double kSendDown = 0.00032;  // (Live writes a send that is all the way down as -70 dB, 0.000316)
      if (t.kind == AlsTrack::Kind::Return && std::any_of(t.sends.begin(), t.sends.end(), [](double g) { return g > kSendDown; }))
        rep.notes_.push_back(t.name + ": its sends to other returns not imported");
    }
    auto lane = [&](ParamKind k, const std::vector<AlsPoint>& pts, bool db) -> Status {
      if (pts.empty()) return ok();
      AutomationLane l;
      l.id = ids.lane();
      l.param = ParamRef::track(k, id);
      for (const AlsPoint& q : pts) {
        const Ticks tk = std::max<Ticks>(0, beatTicks(q.time));
        const float v = db ? gainDb(q.value) : static_cast<float>(std::clamp(q.value, -1.0, 1.0));
        if (!l.points.empty() && l.points.back().tick >= tk) l.points.back().curve = 0.0f;
        l.points.push_back({std::max(tk, l.points.empty() ? tk : l.points.back().tick), v, 0.0f, ids.breakpoint()});
      }
      ++rep.automationLanes;
      return take(AddAutomationLane{id, std::make_shared<const AutomationLane>(std::move(l))});
    };
    PQ_DOC_TRY(lane(ParamKind::TrackVolume, t.volumeEnv, true));
    PQ_DOC_TRY(lane(ParamKind::TrackPan, t.panEnv, false));
    return ok();
  };
  for (const auto& [t, id] : made) PQ_DOC_TRY(mixer(*t, id, false));
  if (p.master) PQ_DOC_TRY(mixer(set.master, p.master->id, true));
  for (size_t i = 0; i < set.sendsPre.size() && i < returns.size(); ++i)
    if (set.sendsPre[i]) {
      EditResult pre = setReturnSendsPreFader(*sc.snap, returns[i], true);
      PQ_DOC_TRY(takeAll(pre));
    }

  // 4. The clips.
  std::map<std::string, SampleId> samples;  // absolute path → table entry
  std::vector<std::map<std::string, SampleId>::iterator> samplesAdded;  // in their order: what a device that fails takes back
  SampleFinder finder(opt.alsDir);
  // A sample of the set into the table once (path / relativePath as Live names it); invalid: not found (reported).
  auto sampleOf = [&](const std::string& path, const std::string& relativePath) -> Result<SampleId> {
    const std::string abs = finder.find(path, relativePath);
    if (abs.empty() || !opt.probe) {
      rep.missingSamples.push_back(relativePath.empty() ? path : relativePath);
      return SampleId{};
    }
    if (const auto it = samples.find(abs); it != samples.end()) return it->second;
    Result<SampleRef> s = makeSampleRef(ids, abs, opt.projectDir, opt.probe);
    if (!s) {
      rep.missingSamples.push_back(abs + " (" + s.error().message + ")");
      return SampleId{};
    }
    samplesAdded.push_back(samples.emplace(abs, s->id).first);
    PQ_DOC_TRY(take(AddSample{*s}));
    return s->id;
  };
  for (const auto& [t, id] : made) {
    if (t->kind != AlsTrack::Kind::Midi && t->kind != AlsTrack::Kind::Audio) continue;
    const Track* track = findTrackPtr(*sc.snap, id);
    if (track == nullptr) return notFound("an imported track went missing");
    const Colour trackColour = track->colour;  // (the first clip added replaces the track)
    InputPitchMapPtr map;
    for (const AlsClip& c : t->clips) {
      const Ticks start = std::max<Ticks>(0, beatTicks(c.start));
      const Ticks length = std::max<Ticks>(1, beatTicks(c.end - c.start));
      const Colour colour = c.colour >= 0 ? alsColour(c.colour) : trackColour;
      if (!c.audio) {
        if (t->kind != AlsTrack::Kind::Midi) continue;
        if (!map) {
          Result<InputPitchMapPtr> m = buildInputPitchMap(*sc.snap, id);
          if (!m) return std::move(m).error();
          map = std::move(*m);
        }
        NoteClip nc;
        nc.id = ids.clip();
        nc.name = c.name;
        nc.colour = colour;
        nc.start = start;
        nc.length = length;
        nc.contentStart = beatTicks(c.loopStart + (c.loopOn ? c.startRelative : 0.0));
        nc.loop = ClipLoop{c.loopOn, beatTicks(c.loopStart), std::max(beatTicks(c.loopEnd), beatTicks(c.loopStart) + 1)};
        nc.active = !c.disabled;
        std::vector<Note> notes;
        notes.reserve(c.notes.size());
        for (const AlsNote& an : c.notes) {
          Note n;
          n.id = ids.note();
          n.start = beatTicks(an.time);
          n.length = std::max<Ticks>(1, beatTicks(an.duration));
          const InputPitch& k = map->at(static_cast<uint8_t>(std::clamp(an.key, 0, 127)));
          n.pitch = k.mapped ? k.id : map->atHz(keyHz(an.key), 0.5).id;
          n.velocity = std::clamp(an.velocity, 1.0f, 127.0f);
          n.releaseVelocity = std::clamp(an.offVelocity, 0.0f, 127.0f);
          n.chance = std::clamp(an.probability, 0.0f, 1.0f);
          n.velocityRange = std::clamp(an.velocityDeviation, -127.0f, 127.0f);
          if (!an.enabled) n.flags |= kNoteDisabled;
          notes.push_back(n);
        }
        Result<NoteSeq> seq = NoteSeq::fromNotes(std::move(notes));
        if (!seq) return std::move(seq).error();
        nc.notes = std::move(*seq);
        rep.notes += static_cast<uint32_t>(nc.notes.size());
        PQ_DOC_TRY(take(AddClip{id, std::make_shared<const NoteClip>(std::move(nc)), nullptr, {}}));
        ++rep.midiClips;
        continue;
      }
      if (t->kind != AlsTrack::Kind::Audio) continue;
      Result<SampleId> found = sampleOf(c.path, c.relativePath);
      if (!found) return std::move(found).error();
      const SampleId sid = *found;
      if (!sid.valid()) continue;
      const SampleRef* sref = doc::findSample(*sc.snap, sid);
      const double rate = sref ? sref->rate : 48000.0;
      AudioClip a;
      a.id = ids.clip();
      a.name = c.name;
      a.colour = colour;
      a.start = start;
      a.length = length;
      a.sample = sid;
      a.warp = warpOf(c);
      a.gainDb = gainDb(c.gain, kMinClipGainDb, kMaxClipGainDb);
      a.transpose = AudioTranspose::inCents(std::clamp(c.pitchCoarse * 100.0, -kMaxTransposeCents, kMaxTransposeCents));
      a.detuneCents = static_cast<float>(std::clamp(c.pitchFine, -kMaxDetuneCents, kMaxDetuneCents));
      a.reverse = c.reversed;
      a.active = !c.disabled;
      if (isWarped(a.warp)) {
        a.contentStart = beatTicks(c.loopStart + (c.loopOn ? c.startRelative : 0.0));
        a.loop = ClipLoop{c.loopOn, beatTicks(c.loopStart), std::max(beatTicks(c.loopEnd), beatTicks(c.loopStart) + 1)};
        for (const AlsWarpMarker& m : c.markers) {
          const WarpMarker wm{m.seconds * rate, beatTicks(m.beats)};
          if (a.markers.empty() || (wm.sourceFrame > a.markers.back().sourceFrame && wm.content > a.markers.back().content))
            a.markers.push_back(wm);
        }
        if (c.markers.size() >= 2) {
          const AlsWarpMarker& m0 = c.markers.front();
          const AlsWarpMarker& m1 = c.markers.back();
          if (m1.seconds > m0.seconds && m1.beats > m0.beats)
            a.sourceBpm = std::clamp((m1.beats - m0.beats) / (m1.seconds - m0.seconds) * 60.0, kMinBpm, kMaxBpm);
        }
        a.fadeIn = AudioFade{beatTicks(c.fadeIn), 0.0f};
        a.fadeOut = AudioFade{beatTicks(c.fadeOut), 0.0f};
      } else {
        // Unwarped: Live's loop / start values are seconds of the source; the clip keeps its duration in seconds.
        a.contentStartFrame = std::max(0.0, (c.loopStart + (c.loopOn ? c.startRelative : 0.0)) * rate);
        // AQ.21: at the set's tempo where the clip lies (its manual tempo said nothing about an automated one).
        const Ticks from = beatTicks(c.start), to = beatTicks(c.end);
        a.seconds = std::max(1e-3, setClock->ticksToSeconds(to) - setClock->ticksToSeconds(from));
        a.fadeIn = AudioFade{beatTicks(c.fadeIn * setClock->bpmAt(from) / 60.0), 0.0f};
        a.fadeOut = AudioFade{beatTicks(c.fadeOut * setClock->bpmAt(std::max(from, to - 1)) / 60.0), 0.0f};
      }
      PQ_DOC_TRY(take(AddClip{id, nullptr, std::make_shared<const AudioClip>(std::move(a)), {}}));
      ++rep.audioClips;
    }
  }
  // 5. AL.2 / AL.3: the devices, onto each track's path (or into a rack's chain) in their order: Live's devices as our
  // modules, racks as racks, plug-ins by class id; parameters in our units with their automation and macro mappings.
  {
    std::map<std::string, uint32_t> skipped;
    struct Key {  // a sidechain's cable: made last, when its source track has its devices
      const AlsDevice* live;
      DeviceId device, input;  // input: the module's Sidechain group, or the plug-in
      std::string param;
      DeviceId on;  // the module's switch
    };
    std::vector<Key> keys;
    // The drum pads' devices, out of the racks around them: `keys`, `envelopeUsed` and `macroUsed` point into a device until the end.
    std::deque<std::vector<AlsDevice>> padDevices;
    std::map<std::string, std::vector<std::string>> without;  // "Operator: feedback not imported" → the tracks whose device has it
    std::vector<std::map<std::string, std::vector<std::string>>::iterator> lossesNamed;  // `without`'s entries in their order, as samplesAdded
    auto lose = [&](const std::string& what, const std::string& on) {
      const auto it = without.try_emplace(what).first;
      it->second.push_back(on);
      lossesNamed.push_back(it);
    };
    std::set<const std::vector<AlsPoint>*> envelopeUsed;  // Live's envelopes made into lanes
    std::set<const AlsMacroMap*> macroUsed;               // its macro mappings that have a control of ours (or were counted as skipped)
    // Where a device goes: a track's main path (chain invalid) or the end of a rack chain's series.
    struct Target {
      TrackId track;
      DeviceId chain;
      bool midi = false;  // the track is a MIDI track (instruments go only there)
      bool off = false;   // every device put there is switched off (Live's rack around them was, and is not made)
    };
    // The rack whose macros a device's mapped parameters name (Live: the innermost rack holding it): any chain of ours
    // and Live's rack device (its macro values); invalid: none (a mapping is counted as not made).
    struct Rack {
      DeviceId id;
      const AlsDevice* live = nullptr;
    };
    struct Ctx {
      const AlsDevice* d = nullptr;
      Rack rack;
    };
    auto trackOfDevice = [&](DeviceId d) -> TrackId {
      const DeviceLoc l = findDevice(*sc.snap, d);
      return l.track != nullptr ? l.track->id : TrackId{};
    };
    // The shallowest member of `root` that `pick` takes (breadth first, eight levels).
    auto memberIf = [&](DeviceId root, const auto& pick) -> DeviceId {
      const DeviceLoc loc = findDevice(*sc.snap, root);
      if (loc.device == nullptr) return {};
      std::vector<DeviceId> level{root};
      for (int depth = 0; depth < 8 && !level.empty(); ++depth) {
        std::vector<DeviceId> next;
        for (const DevicePtr& d : loc.track->devices)
          if (std::find(level.begin(), level.end(), d->group) != level.end()) {
            if (pick(*d)) return d->id;
            if (isGroupDevice(*d)) next.push_back(d->id);
          }
        level = std::move(next);
      }
      return {};
    };
    auto member = [&](DeviceId root, std::string_view name) {
      return memberIf(root, [&](const Device& d) { return d.name == name; });
    };
    // A lane on device param `param` of `dev` from Live's points, each value through `pos` (Live's value → our knob
    // position).
    auto laneOn = [&](DeviceId dev, const std::string& param, const std::vector<AlsPoint>& pts, const auto& pos) -> Status {
      const TrackId track = trackOfDevice(dev);
      if (pts.empty() || !track.valid()) return ok();
      AutomationLane l;
      l.id = ids.lane();
      l.param = ParamRef::device(dev, param);
      l.paramName = param;
      for (const AlsPoint& q : pts) {
        const double v = pos(q.value);
        if (!std::isfinite(v)) continue;
        const Ticks tk = std::max<Ticks>(0, beatTicks(q.time));
        if (!l.points.empty() && l.points.back().tick >= tk) l.points.back().curve = 0.0f;
        l.points.push_back({std::max(tk, l.points.empty() ? tk : l.points.back().tick), static_cast<float>(v), 0.0f, ids.breakpoint()});
      }
      if (l.points.empty()) return ok();
      ++rep.automationLanes;
      ++rep.deviceAutomation;
      // (Read, it was counted as another parameter's envelope: once, however many of our values it drives.)
      if (envelopeUsed.insert(&pts).second && rep.skippedAutomation > 0) --rep.skippedAutomation;
      return take(AddAutomationLane{track, std::make_shared<const AutomationLane>(std::move(l))});
    };
    // Macro `mm.macro` of `rack` mapped onto `dev`.`param` over [minPos, maxPos] (knob positions). A mapping refused
    // (no rack, a control outside it) is counted, not fatal.
    auto macroMap = [&](const Rack& rack, DeviceId dev, const std::string& param, const AlsMacroMap& mm, double minPos,
                        double maxPos) -> Status {
      macroUsed.insert(&mm);
      if (!rack.id.valid() || rack.live == nullptr || !std::isfinite(minPos) || !std::isfinite(maxPos)) {
        ++rep.skippedMacroMappings;
        return ok();
      }
      const double value = std::clamp(rack.live->param("MacroControls." + std::to_string(mm.macro), 0.0), 0.0, kMacroMax);
      EditResult r = mapMacro(*sc.snap, ids, rack.id, static_cast<uint32_t>(mm.macro), dev, param, value);
      if (!r) {
        ++rep.skippedMacroMappings;
        return ok();
      }
      const WireId w = r->wires.empty() ? WireId{} : r->wires.front();
      PQ_DOC_TRY(takeAll(r));
      if (w.valid()) {
        EditResult m = setMacroMapping(*sc.snap, w, std::clamp(minPos, 0.0, 1.0), std::clamp(maxPos, 0.0, 1.0));
        PQ_DOC_TRY(takeAll(m));
      }
      ++rep.macroMappings;
      return ok();
    };
    // Value block `name` of `root` ← Live's parameter `path` (`fallback` when the set has none) through `conv` (Live's
    // value → our units, clamped to the block's range); its automation and its macro mapping on the block too. A block
    // the module has not: left alone.
    auto bind = [&](DeviceId root, std::string_view name, const Ctx& c, const std::string& path, double fallback,
                    const auto& conv) -> Status {
      const DeviceId v = member(root, name);
      const Device* dev = v.valid() ? findDevice(*sc.snap, v).device : nullptr;
      const dsp::Curve* cp = dev != nullptr ? dev->curve(kValueParam) : nullptr;
      if (cp == nullptr) return ok();
      const dsp::Curve cv = *cp;
      auto pos = [&](double live) {
        const double u = conv(live);
        if (!std::isfinite(u)) return std::numeric_limits<double>::quiet_NaN();
        const double k = std::clamp(u, std::min(cv.min, cv.max), std::max(cv.min, cv.max));
        return dsp::curvePosition(cv, dsp::curveOutput(cv, k), 0.0);
      };
      const double now = pos(c.d->param(path, fallback));
      if (std::isfinite(now)) PQ_DOC_TRY(take(SetDeviceParam{v, std::string(kValueParam), now}));
      if (const auto it = c.d->automation.find(path); it != c.d->automation.end())
        PQ_DOC_TRY(laneOn(v, std::string(kValueParam), it->second, pos));
      if (const auto it = c.d->macroMaps.find(path); it != c.d->macroMaps.end())
        PQ_DOC_TRY(macroMap(c.rack, v, std::string(kValueParam), it->second, pos(it->second.min), pos(it->second.max)));
      return ok();
    };
    auto same = [](double x) { return x; };
    // The same for param `param` of a native engine (`engine`, a meta device of `type`: its param's own curve).
    auto bindMeta = [&](DeviceId engine, std::string_view type, const char* param, const Ctx& c, const std::string& path,
                        double fallback, const auto& conv) -> Status {
      const Device* dev = findDevice(*sc.snap, engine).device;
      const meta::Type* t = meta::findType(type);
      const int32_t i = t != nullptr ? t->paramIndex(param) : -1;
      if (dev == nullptr || i < 0) return ok();
      const dsp::Curve cv = metaParamCurve(*dev, "", *t, static_cast<size_t>(i));
      auto pos = [&](double live) {
        const double u = conv(live);
        if (!std::isfinite(u)) return std::numeric_limits<double>::quiet_NaN();
        return dsp::curvePosition(cv, std::clamp(u, std::min(cv.min, cv.max), std::max(cv.min, cv.max)), 0.0);
      };
      const double now = pos(c.d->param(path, fallback));
      if (std::isfinite(now)) {
        EditResult r = setMetaParam(*sc.snap, engine, "", type, param, now);
        PQ_DOC_TRY(takeAll(r));
      }
      if (const auto it = c.d->automation.find(path); it != c.d->automation.end()) PQ_DOC_TRY(laneOn(engine, param, it->second, pos));
      if (const auto it = c.d->macroMaps.find(path); it != c.d->macroMaps.end())
        PQ_DOC_TRY(macroMap(c.rack, engine, param, it->second, pos(it->second.min), pos(it->second.max)));
      return ok();
    };
    // Value block `name` of `root` to `units` (no Live parameter behind it: a constant of the mapping).
    auto setUnits = [&](DeviceId root, std::string_view name, double units) -> Status {
      static const AlsDevice kNone;
      return bind(root, name, Ctx{&kNone, {}}, std::string(), units, same);
    };
    auto dbOf = [](double linear) { return linear > 1e-9 ? 20.0 * std::log10(linear) : -200.0; };
    auto pick = [](double v, std::initializer_list<double> table) {
      const size_t i = static_cast<size_t>(std::clamp<long>(std::lround(v), 0, static_cast<long>(table.size()) - 1));
      return *(table.begin() + i);
    };
    auto ms = [](double v) { return v / 1000.0; };
    auto noteHz = [](double note) { return 440.0 * std::exp2((note - 69.0) / 12.0); };
    // Live's Resonance 0 … 1.25 → Q 0.707 … ≈ 9 (an approximation: Live's resonance is its own scale).
    auto resQ = [](double r) { return 0.7071 * std::exp2(3.0 * r); };
    // A new device into `t`: a module (kModuleItemPrefix + key) or any other patch; its id in `m`.
    auto addTo = [&](const Target& t, std::string patch, DeviceKind kind, DeviceId& m) -> Status {
      EditResult a = t.chain.valid() ? addToChain(*sc.snap, ids, t.chain, std::move(patch), kind)
                                     : addDevice(*sc.snap, ids, t.track, std::move(patch), kind, kAppend);
      if (!a) return std::move(a).error();
      m = a->devices.empty() ? DeviceId{} : a->devices.front();
      return takeAll(a);
    };
    auto add = [&](const Target& t, const char* key, DeviceId& m) {
      return addTo(t, std::string(kModuleItemPrefix) + key, DeviceKind::AudioEffect, m);
    };
    // Live's 22 beat rates, 1/64 … 8 bars, in beats.
    auto beatRate = [&](double x) {
      return 4.0 * pick(x, {1.0 / 64, 1.0 / 48, 1.0 / 32, 1.0 / 24, 1.0 / 16, 1.0 / 12, 1.0 / 8, 1.0 / 6, 3.0 / 16, 1.0 / 4, 5.0 / 16,
                            1.0 / 3, 3.0 / 8, 1.0 / 2, 3.0 / 4, 1.0, 1.5, 2.0, 3.0, 4.0, 6.0, 8.0});
    };
    // The LFO in `m` synced, a cycle of beatsOf(Live's value of `path`): onto our list; one that is not in it (5/16, 3 and 6
    // bars …) as its rate in Hz at the set's tempo, a lane or a macro on the rate takes the nearest.
    auto syncedRate = [&](DeviceId m, const Ctx& c, const std::string& path, double fallback, const auto& beatsOf) -> Status {
      auto nearest = [&](double x) {
        size_t best = 0;
        auto off = [&](size_t i) { return std::abs(std::log2(lfoSyncRateBeats(i) / beatsOf(x))); };
        for (size_t i = 1; i < kLfoSyncRateCount; ++i)
          if (off(i) < off(best)) best = i;
        return static_cast<double>(best);
      };
      const double now = c.d->param(path, fallback), beats = beatsOf(now);
      const bool ours = std::abs(lfoSyncRateBeats(static_cast<size_t>(nearest(now))) - beats) < 1e-9;
      if (!ours && c.d->automation.count(path) == 0 && c.d->macroMaps.count(path) == 0)
        return setUnits(m, "Rate", std::clamp(set.tempo, kMinBpm, kMaxBpm) / 60.0 / beats);
      PQ_DOC_TRY(setUnits(m, "Sync", 1.0));
      return bind(m, "Sync Rate", c, path, fallback, nearest);
    };
    // The LFO inside Auto Pan / Auto Filter from Live's Lfo record: its rate in Hz, or synced.
    auto lfo = [&](DeviceId m, const Ctx& c) -> Status {
      if (c.d->param("Lfo/RateType", 0.0) < 0.5) {
        PQ_DOC_TRY(bind(m, "Rate", c, "Lfo/Frequency", 1.0, same));
      } else {
        PQ_DOC_TRY(syncedRate(m, c, "Lfo/BeatRate", 9.0, [&](double x) { return beatRate(x); }));
      }
      return bind(m, "Stereo Phase", c, "Lfo/Phase", 180.0, [](double deg) { return std::fmod(deg, 360.0) / 360.0; });
    };

    // A new rack in `t` (an Audio Effect Rack inside a chain goes onto the track's path first, then into the chain
    // whole); its first chain.
    auto newRack = [&](const Target& t, bool instrument) -> Result<DeviceId> {
      if (t.chain.valid()) {  // an Instrument Rack's chain is fed only once it holds an instrument
        const DeviceLoc l = findDevice(*sc.snap, t.chain);
        if (l.track == nullptr || !rackOfChain(*sc.snap, *l.track, t.chain))
          return Error{ErrorCode::InvalidArgument, "its chain holds no instrument of ours to feed it", {}};
      }
      EditResult a = addRack(*sc.snap, ids, t.track, instrument, kAppend);
      if (!a) return std::move(a).error();
      const DeviceId chain = a->devices.front();
      PQ_DOC_TRY(takeAll(a));
      if (t.chain.valid()) {
        EditResult mv = moveIntoChain(*sc.snap, ids, chain, kAppend, t.chain);
        PQ_DOC_TRY(takeAll(mv));
      }
      return chain;
    };
    // A device of Live's that is switched off and becomes SEVERAL parallel chains: they go into a chain of their own, and
    // that one is switched off. Each of them switched off would pass the input on, so it came out once per chain.
    auto offAround = [&](const Target& t, const std::string& name) -> Result<Target> {
      Result<DeviceId> outer = newRack(t, false);
      if (!outer) return std::move(outer).error();
      EditResult rn = renameChain(*sc.snap, *outer, name);
      PQ_DOC_TRY(takeAll(rn));
      return Target{t.track, *outer, t.midi};
    };
    auto rackChain = [&](DeviceId first, size_t i) -> Result<DeviceId> {  // chain i of the rack (made after the first)
      if (i == 0) return first;
      EditResult a = addChain(*sc.snap, ids, first);
      if (!a) return std::move(a).error();
      const DeviceId chain = a->devices.front();
      PQ_DOC_TRY(takeAll(a));
      return chain;
    };
    auto chainMixer = [&](DeviceId chain, const AlsChain& c) -> Status {
      EditResult m = setChainMixer(*sc.snap, chain, gainDb(c.volume), static_cast<float>(std::clamp(c.pan, -1.0, 1.0)));
      PQ_DOC_TRY(takeAll(m));
      if (!c.on) {
        EditResult a = setChainActive(*sc.snap, chain, false);
        PQ_DOC_TRY(takeAll(a));
      }
      if (c.solo) {
        EditResult s = setChainSolo(*sc.snap, chain, true, false);
        PQ_DOC_TRY(takeAll(s));
      }
      if (!c.name.empty()) {
        EditResult n = renameChain(*sc.snap, chain, c.name);
        PQ_DOC_TRY(takeAll(n));
      }
      return ok();
    };
    // A key / velocity zone of Live's (MIDI keys, velocities; a fade from Min up to CrossfadeMin) on chain `chain`
    // (keys as Hz: our Hz key zones); the whole range: none.
    auto zones = [&](DeviceId chain, int32_t kLo, int32_t kHi, int32_t kFadeLo, int32_t kFadeHi, int32_t vLo, int32_t vHi,
                     int32_t vFadeLo, int32_t vFadeHi) -> Status {
      auto hz = [&](int32_t key) { return std::clamp(keyHz(key), 1.0, 100000.0); };
      if (kLo > 0 || kHi < 127) {
        Zone z{hz(kLo), hz(std::clamp(kFadeLo, kLo, kHi)), hz(std::clamp(kFadeHi, kLo, kHi)), hz(kHi)};
        if (zoneValid(z, ZoneKind::Key, KeyZoneUnit::Hz)) {
          EditResult r = setChainZone(*sc.snap, ids, chain, ZoneKind::Key, z);
          PQ_DOC_TRY(takeAll(r));
        }
      }
      if (vLo > 1 || vHi < 127) {
        const double lo = std::clamp(vLo, 0, 127), hi = std::clamp(vHi, vLo, 127);
        Zone z{lo, std::clamp<double>(vFadeLo, lo, hi), std::clamp<double>(vFadeHi, lo, hi), hi};
        if (zoneValid(z, ZoneKind::Velocity, KeyZoneUnit::Hz)) {
          EditResult r = setChainZone(*sc.snap, ids, chain, ZoneKind::Velocity, z);
          PQ_DOC_TRY(takeAll(r));
        }
      }
      return ok();
    };
    // After a rack's chains are in: its mapped macros take Live's names and their automation (Live's 0 … 127 → the
    // macro block's 0 … 1).
    auto finishRack = [&](const Rack& rack) -> Status {
      const std::optional<RackInfo> info = rackOf(*sc.snap, rack.id);
      if (!info) return ok();
      for (uint32_t k = 0; k < kMacroCount; ++k) {
        const DeviceId block = info->macros[k].block;
        if (!block.valid()) continue;
        const std::string n = k < rack.live->macroNames.size() ? rack.live->macroNames[k] : std::string();
        if (!n.empty() && n != "Macro " + std::to_string(k + 1)) {
          EditResult r = renameMacro(*sc.snap, rack.id, k, n);
          PQ_DOC_TRY(takeAll(r));
        }
        if (const auto it = rack.live->automation.find("MacroControls." + std::to_string(k)); it != rack.live->automation.end())
          PQ_DOC_TRY(laneOn(block, std::string(kValueParam), it->second, [](double v) { return std::clamp(v / kMacroMax, 0.0, 1.0); }));
      }
      return ok();
    };

    // ---- Simpler / Sampler → our Sampler `s` (its engine, filter, envelope) ----
    // Live's voices menu (Globals/NumVoices is its index).
    constexpr uint32_t kLiveVoices[] = {1, 2, 3, 4, 5, 6, 8, 10, 12, 14, 16, 20, 24, 32};
    auto samplerFrom = [&](DeviceId s, const Ctx& c, const AlsSamplePart* part, bool simpler, bool polyphony) -> Status {
      const AlsDevice& d = *c.d;
      const DeviceId engine = samplerEngineOf(*sc.snap, s);
      if (!engine.valid()) return ok();
      const uint32_t mode = simpler ? static_cast<uint32_t>(std::clamp(d.param("Globals/PlaybackMode", 0.0), 0.0, 2.0)) : 0u;
      double frames = 0.0;
      if (part != nullptr) {
        Result<SampleId> sid = sampleOf(part->path, part->relativePath);
        if (!sid) return std::move(sid).error();
        if (sid->valid()) {
          const SampleRef* sref = doc::findSample(*sc.snap, *sid);
          frames = sref != nullptr ? static_cast<double>(sref->frames) : part->frames;
          const double rate = sref != nullptr ? sref->rate : part->rate;
          std::vector<float> slices;
          if (mode == 2)
            for (const double t : part->slices) slices.push_back(static_cast<float>(t * rate));
          // The root: the key the sample plays unchanged at; a part's Detune raises the playback, so the root lowers.
          const double root = keyHz(part->rootKey) * std::exp2(-part->detune / 1200.0);
          EditResult r = setSamplerSample(*sc.snap, s, *sid, std::clamp(root, 8.0, 20000.0), std::move(slices));
          PQ_DOC_TRY(takeAll(r));
        }
      }
      auto setting = [&](const char* name, double v) -> Status {
        EditResult r = setMetaSetting(*sc.snap, engine, "", "sampler", name, v);
        return takeAll(r);
      };
      if (mode != 0) PQ_DOC_TRY(setting("mode", mode));
      if (part != nullptr && part->warped) {  // Live: 0 Beats, 1 Tones, 2 Texture, 3 Re-Pitch, 4 Complex, 6 Pro
        constexpr double kWarp[] = {2, 3, 4, 1, 5, 2, 6};
        PQ_DOC_TRY(setting("warp", kWarp[std::clamp(part->warpMode, 0, 6)]));
      }
      // Start / end / loop as fractions of the sample: the part's region, then (Simpler) its Start / Length controls
      // within it and its loop at the end of what plays.
      if (part != nullptr && frames > 0.0) {
        const double rs = std::clamp(part->start / frames, 0.0, 1.0);
        const double re = std::clamp(part->end > part->start ? part->end / frames : 1.0, rs, 1.0);
        const double span = re - rs;
        if (simpler) {
          const double start = rs + std::clamp(d.param("Player/LoopModulators/SampleStart", 0.0), 0.0, 1.0) * span;
          const double end = std::min(re, start + std::clamp(d.param("Player/LoopModulators/SampleLength", 1.0), 0.0, 1.0) * span);
          PQ_DOC_TRY(bindMeta(engine, "sampler", "start", c, "Player/LoopModulators/SampleStart", 0.0,
                              [&](double x) { return rs + std::clamp(x, 0.0, 1.0) * span; }));
          PQ_DOC_TRY(bindMeta(engine, "sampler", "end", c, "Player/LoopModulators/SampleLength", 1.0,
                              [&](double x) { return std::min(re, start + std::clamp(x, 0.0, 1.0) * span); }));
          const bool loopOn = d.param("Player/LoopModulators/LoopOn", 0.0) >= 0.5;
          PQ_DOC_TRY(setting("loop", loopOn ? 1.0 : 0.0));
          if (loopOn) {
            const double length = std::clamp(d.param("Player/LoopModulators/LoopLength", 1.0), 0.0, 1.0) * (end - start);
            PQ_DOC_TRY(bindMeta(engine, "sampler", "loopStart", c, "", end - length, same));
            PQ_DOC_TRY(bindMeta(engine, "sampler", "loopLength", c, "", length, same));
          }
        } else {
          PQ_DOC_TRY(bindMeta(engine, "sampler", "start", c, "", rs, same));
          PQ_DOC_TRY(bindMeta(engine, "sampler", "end", c, "", re, same));
          const int32_t lm = part->loopMode == 1 || part->loopMode == 2 ? part->loopMode : 0;
          PQ_DOC_TRY(setting("loop", lm));
          if (lm != 0 && part->loopEnd > part->loopStart) {
            PQ_DOC_TRY(bindMeta(engine, "sampler", "loopStart", c, "", std::clamp(part->loopStart / frames, 0.0, 1.0), same));
            PQ_DOC_TRY(bindMeta(engine, "sampler", "loopLength", c, "", std::clamp((part->loopEnd - part->loopStart) / frames, 0.0, 1.0), same));
          }
        }
      }
      PQ_DOC_TRY(bindMeta(engine, "sampler", "transpose", c, "Pitch/TransposeKey", 0.0, same));
      PQ_DOC_TRY(bindMeta(engine, "sampler", "detune", c, "Pitch/TransposeFine", 0.0, same));
      const double partDb = part != nullptr ? dbOf(part->volume) : 0.0;
      PQ_DOC_TRY(bindMeta(engine, "sampler", "gain", c, "VolumeAndPan/Volume", 0.0, [&](double db) { return db + partDb; }));
      // The filter (its EQ band group): on / off, type (Live: lowpass, highpass, bandpass, notch; Morph keeps ours),
      // frequency, resonance, slope (24 dB: two stages).
      if (const DeviceId filter = member(s, "Filter"); filter.valid()) {
        const std::string f = "Filter/Slot/Value/SimplerFilter/";
        const bool on = d.param("Filter/IsOn", 0.0) >= 0.5;
        if (on) {
          const double type = d.param(f + "Type", 0.0);
          if (type < 3.5) PQ_DOC_TRY(bind(filter, "Type", c, f + "Type", 0.0, [&](double x) { return pick(x, {0.0, 1.0, 2.0, 3.0}); }));
          PQ_DOC_TRY(bind(filter, "Frequency", c, f + "Freq", 22000.0, same));
          PQ_DOC_TRY(bind(filter, "Q", c, f + "Res", 0.0, resQ));
          PQ_DOC_TRY(bind(filter, "Stages", c, f + "Slope", 1.0, [](double x) { return x >= 0.5 ? 2.0 : 1.0; }));
        }
        const Device* fd = findDevice(*sc.snap, filter).device;
        if (fd != nullptr && fd->active != on) PQ_DOC_TRY(take(SetDeviceActive{filter, on}));
      }
      // The amp: One-Shot's fades (ms), else the envelope (ms, sustain linear).
      if (mode == 1) {
        PQ_DOC_TRY(bindMeta(engine, "sampler", "fadeIn", c, "VolumeAndPan/OneShotEnvelope/FadeInTime", 0.1, ms));
        PQ_DOC_TRY(bindMeta(engine, "sampler", "fadeOut", c, "VolumeAndPan/OneShotEnvelope/FadeOutTime", 0.1, ms));
      } else if (const DeviceId envGroup = member(s, "Envelope"); envGroup.valid()) {
        const DeviceId env = memberIf(envGroup, [](const Device& x) { return isMetaDevice(x) && metaDeviceType(x) == "envelope"; });
        if (env.valid()) {
          const std::string a = "VolumeAndPan/Envelope/";
          PQ_DOC_TRY(bindMeta(env, "envelope", "attack", c, a + "AttackTime", 0.1, ms));
          PQ_DOC_TRY(bindMeta(env, "envelope", "decay", c, a + "DecayTime", 600.0, ms));
          PQ_DOC_TRY(bindMeta(env, "envelope", "sustain", c, a + "SustainLevel", 1.0, same));
          PQ_DOC_TRY(bindMeta(env, "envelope", "release", c, a + "ReleaseTime", 50.0, ms));
        }
      }
      // Voices and glide: the instrument group's polyphony (a Sampler heading a track).
      if (polyphony) {
        const auto vi = static_cast<size_t>(std::clamp(d.param("Globals/NumVoices", 5.0), 0.0, 13.0));
        const uint32_t voices = kLiveVoices[vi];
        PQ_DOC_TRY(take(SetDeviceSetting{s, std::string(kGroupVoices), static_cast<double>(voices)}));
        if (voices == 1) PQ_DOC_TRY(take(SetDeviceSetting{s, std::string(kGroupMono), 1.0}));
        if (d.param("Globals/PortamentoMode", 0.0) >= 0.5)
          PQ_DOC_TRY(take(SetDeviceSetting{s, std::string(kGroupGlide), std::max(0.0, d.param("Globals/PortamentoTime", 50.0) / 1000.0)}));
      }
      return ok();
    };

    // Named in the report: what of device `d` (`label`: ours) is not there, `lost`; and each of its parameters that Live moves
    // (an envelope, a macro) and nothing of ours follows, but those that start with one of `silent` (not heard, or named in `lost`).
    auto nameLosses = [&](const AlsDevice& d, const std::string& label, TrackId track, const std::set<std::string>& lost,
                          const std::vector<std::string>& silent) {
      const std::string on = findTrackPtr(*sc.snap, track)->name;
      for (const std::string& what : lost) lose(label + ": " + what + " not imported", on);
      auto heard = [&](const std::string& path) {
        return std::none_of(silent.begin(), silent.end(), [&](const std::string& s) { return path.starts_with(s); });
      };
      for (const auto& [path, points] : d.automation)
        if (envelopeUsed.count(&points) == 0 && heard(path)) lose(label + ": automation of " + path + " not imported", on);
      for (const auto& [path, map] : d.macroMaps)
        if (macroUsed.count(&map) == 0 && heard(path)) lose(label + ": a macro on " + path + " not imported", on);
    };

    // Blocks made and wired inside a mapped instrument's group. (`cutWires`: every wire `match` takes.)
    auto joinWire = [&](DeviceId from, std::string_view port, DeviceId to, std::string_view param) -> Status {
      EditResult r = connectWire(*sc.snap, ids, from, std::string(port), to, std::string(param));
      return takeAll(r);
    };
    auto cutWires = [&](const auto& match) -> Status {
      std::vector<WireId> gone;
      for (const Wire& w : wiresOf(*sc.snap))
        if (match(w)) gone.push_back(w.id);
      if (gone.empty()) return ok();
      EditResult r = deleteWires(*sc.snap, gone);
      return takeAll(r);
    };
    auto pasteIn = [&](DeviceId group, const BlockSet& blocks) -> Result<DeviceId> {
      EditResult r = pasteBlocks(*sc.snap, ids, trackOfDevice(group), blocks, group);
      if (!r) return std::move(r).error();
      const DeviceId id = r->devices.front();
      PQ_DOC_TRY(takeAll(r));
      return id;
    };
    auto atomIn = [&](DeviceId group, std::string_view of, std::string name) -> Result<DeviceId> {
      auto b = std::make_shared<Device>(*makeDevice(ids.device(), std::string(kAtomDevicePrefix) + std::string(of), DeviceKind::AudioEffect));
      b->name = std::move(name);
      BlockSet blocks;
      blocks.devices.push_back(std::move(b));
      return pasteIn(group, blocks);
    };
    auto valueIn = [&](DeviceId group, std::string name, const dsp::Curve& curve, double units) -> Result<DeviceId> {
      const double at = dsp::curvePosition(curve, dsp::curveOutput(curve, units), 0.0);
      auto b = std::make_shared<Device>(*makeDevice(ids.device(), std::string(kValueDevice), DeviceKind::AudioEffect));
      b->name = std::move(name);
      b->params = {DeviceValue{std::string(kValueParam), at}};
      b->defaultPosition = at;
      b->curves = {ControlCurve{std::string(kValueParam), curve}};
      BlockSet blocks;
      blocks.devices.push_back(std::move(b));
      return pasteIn(group, blocks);
    };
    auto constantIn = [&](DeviceId group, double v) {
      char name[32];
      std::snprintf(name, sizeof name, "%g", v);
      return valueIn(group, name, dsp::curvePreset(dsp::CurvePreset::Linear, v, v), v);
    };
    auto engineOf = [&](DeviceId group, std::string_view type) {
      return memberIf(group, [&](const Device& x) { return isMetaDevice(x) && metaDeviceType(x) == type; });
    };
    // One constant a channel, side by side.
    auto channelsIn = [&](DeviceId group, const std::vector<double>& v) -> Result<std::pair<DeviceId, std::string>> {
      std::vector<std::pair<DeviceId, std::string>> parts;
      for (const double x : v) {
        Result<DeviceId> k = constantIn(group, x);
        if (!k) return std::move(k).error();
        parts.emplace_back(*k, std::string(kValueOutput));
      }
      while (parts.size() > 1) {
        std::vector<std::pair<DeviceId, std::string>> pairs;
        for (size_t i = 0; i < parts.size(); i += 2) {
          if (i + 1 == parts.size()) {
            pairs.push_back(parts[i]);
            continue;
          }
          Result<DeviceId> pack = atomIn(group, "pack", "lanes");
          if (!pack) return std::move(pack).error();
          PQ_DOC_TRY(joinWire(parts[i].first, parts[i].second, *pack, "in0"));
          PQ_DOC_TRY(joinWire(parts[i + 1].first, parts[i + 1].second, *pack, "in1"));
          pairs.emplace_back(*pack, "out");
        }
        parts = std::move(pairs);
      }
      return parts.front();
    };
    // The note's Hz in `group` with a channel per entry of `parts` (−1 … 1), each detuned by its part of value block `name`
    // (cents, 0 … `most`; Live's `path` through `conv`): what reads it runs once a channel. Its `out`.
    auto detunedIn = [&](DeviceId group, const std::string& name, const Ctx& c, const std::string& path, double most, const auto& conv,
                         const std::vector<double>& parts) -> Result<DeviceId> {
      dsp::Curve cv = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, most);
      cv.unit = dsp::CurveUnit::Cents;
      Result<DeviceId> amount = valueIn(group, name, cv, 0.0);
      if (!amount) return std::move(amount).error();
      PQ_DOC_TRY(bind(group, name, c, path, 0.0, conv));
      Result<std::pair<DeviceId, std::string>> each = channelsIn(group, parts);
      if (!each) return std::move(each).error();
      Result<DeviceId> cents = atomIn(group, "mul", "detune");
      if (!cents) return std::move(cents).error();
      Result<DeviceId> ratio = atomIn(group, "cents_to_hz", "detune ratio");
      if (!ratio) return std::move(ratio).error();
      Result<DeviceId> unity = constantIn(group, 1.0);
      if (!unity) return std::move(unity).error();
      Result<DeviceId> hz = atomIn(group, "mul", "x detune");
      if (!hz) return std::move(hz).error();
      PQ_DOC_TRY(joinWire(*amount, kValueOutput, *cents, "a"));
      PQ_DOC_TRY(joinWire(each->first, each->second, *cents, "b"));
      PQ_DOC_TRY(joinWire(*cents, "out", *ratio, "cents"));
      PQ_DOC_TRY(joinWire(*unity, kValueOutput, *ratio, "ref"));
      PQ_DOC_TRY(joinWire(group, kGroupInPort, *hz, "a"));
      PQ_DOC_TRY(joinWire(*ratio, "out", *hz, "b"));
      return *hz;
    };
    // (1 − s) + s · velocity / 100: nothing at velocity 100 (ASSUMED), the level in proportion to it at s = 1. Its `out`.
    auto velocityGainIn = [&](DeviceId group, double s) -> Result<DeviceId> {
      Result<DeviceId> v = atomIn(group, "voice.velocity", "velocity");
      if (!v) return std::move(v).error();
      Result<DeviceId> gain = atomIn(group, "muladd", "velocity gain");
      if (!gain) return std::move(gain).error();
      Result<DeviceId> by = constantIn(group, s * 127.0 / 100.0);
      if (!by) return std::move(by).error();
      Result<DeviceId> rest = constantIn(group, 1.0 - s);
      if (!rest) return std::move(rest).error();
      PQ_DOC_TRY(joinWire(*v, "out", *gain, "a"));
      PQ_DOC_TRY(joinWire(*by, kValueOutput, *gain, "b"));
      PQ_DOC_TRY(joinWire(*rest, kValueOutput, *gain, "c"));
      return *gain;
    };

    // ---- Operator → our Operator `m` ----
    // Its oscillators onto our rows (coarse, fine, phase, wave, level, envelope, velocity), its algorithm onto the cables
    // between them, its filter, pitch envelope and volume as blocks added in the group. Live's values against ours, measured on
    // the previews of Live's own presets unless it says otherwise:
    //   pitch     Coarse (0: a half) · (1 + Fine / 1000)
    //   level     linear, −70 dB is off; a modulator's 1 is ±kOperatorFmCycles cycles of the phase
    //   envelope  ms, falls of 80 dB in the time as ours; levels linear
    //   velocity  velocityGainIn
    //   Spread    two copies of the voice, left and right, S / 10 cents down and up at S % (measured: 20 cents apart at 100 %)
    //   filter    Type as Simpler's, Morph by its nearest type, cutoff following the note about middle C
    // What is not ours (the LFO, noise, a fixed frequency; kOperatorLosses …) is named in the report with its track.
    auto operatorFrom = [&](DeviceId m, const Ctx& c, bool polyphony) -> Status {
      const AlsDevice& d = *c.d;
      const TrackId track = trackOfDevice(m);
      static const AlsDevice kNone;
      const Ctx none{&kNone, {}};
      std::set<std::string> lost;
      std::vector<std::string> silent;  // what is (an oscillator, a section that is off), or is named by a table of losses
      auto moved = [&](const std::string& path) { return d.automation.count(path) != 0 || d.macroMaps.count(path) != 0; };
      // Envelope engine `env` ← Live's record at `at` as `f` has it.
      auto envelopeOn = [&](DeviceId env, const std::string& at, const EnvelopeFit& f) -> Status {
        using S = EnvelopeFit::Shape;
        const double d0 = d.param(at + "DecayTime", 600.0);
        if (f.shape == S::Fall || f.atPeak) PQ_DOC_TRY(bindMeta(env, "envelope", "attack", none, "", 0.0, same));
        else PQ_DOC_TRY(bindMeta(env, "envelope", "attack", c, at + "AttackTime", 0.1, [&](double x) { return ms(f.shape == S::Rise ? x + d0 : x); }));
        if (f.shape == S::Fall) PQ_DOC_TRY(bindMeta(env, "envelope", "decay", c, at + "AttackTime", 0.1, ms));
        else PQ_DOC_TRY(bindMeta(env, "envelope", "decay", c, at + "DecayTime", 600.0, ms));
        if (f.shape == S::Adsr)
          PQ_DOC_TRY(bindMeta(env, "envelope", "sustain", c, at + "SustainLevel", f.base + f.span * f.sustain,
                              [&](double x) { return std::clamp((x - f.base) / f.span, 0.0, 1.0); }));
        else PQ_DOC_TRY(bindMeta(env, "envelope", "sustain", none, "", f.sustain, same));
        PQ_DOC_TRY(bindMeta(env, "envelope", "release", c, at + "ReleaseTime", 50.0, ms));
        namedLosses(d, at, kOperatorEnvelopeLosses, lost);
        for (const AlsLoss& l : kOperatorEnvelopeLosses) silent.push_back(at + l.path);
        if (!f.exact) lost.insert("an envelope's initial and end levels");
        return ok();
      };
      auto level = [](double x) { return x <= kOperatorOff ? 0.0 : x; };

      const auto which = static_cast<size_t>(std::clamp<long>(std::lround(d.param("Globals/Algorithm", 0.0)), 0, 10));
      const OperatorAlgorithm& algorithm = kOperatorAlgorithms[which];
      if (!algorithm.known) lose("Operator: algorithm " + std::to_string(which + 1) + " as we know it from Live's picture, not measured", findTrackPtr(*sc.snap, track)->name);

      // The pitch envelope: one Envelope in cents into the Pitch of every oscillator that listens to it.
      const std::string pe = "PitchEnv/PitchEnv/";
      const double pitchBy = 100.0 * d.param(pe + "EnvelopeAmount", 1.0) * d.param("PitchEnv/PitchEnvAmountA", 100.0) / 100.0;  // cents a semitone
      const EnvelopeFit pf = d.param("PitchEnv/PitchEnvOn", 0.0) >= 0.5 && pitchBy != 0.0
                                 ? fitEnvelope(d.param(pe + "AttackLevel", 0.0), d.param(pe + "DecayLevel", 0.0),
                                               d.param(pe + "SustainLevel", 0.0), d.param(pe + "ReleaseLevel", 0.0))
                                 : EnvelopeFit{};
      DeviceId pitchEnv;
      if (pf.span != 0.0) {
        EngineModuleOptions o;
        o.name = "Pitch Envelope";  // (nothing into it: an Envelope alone is the envelope itself)
        Result<DeviceId> g = pasteIn(m, engineModuleBlocks(ids, ModuleKind::Envelope, o));
        if (!g) return std::move(g).error();
        pitchEnv = *g;
        PQ_DOC_TRY(envelopeOn(engineOf(pitchEnv, "envelope"), pe, pf));
      }

      // Spread: every oscillator reads the note's Hz in two channels, and all behind them runs in stereo.
      const bool spread = d.param("Globals/SpreadAmount", 0.0) > 0.0 || moved("Globals/SpreadAmount");
      DeviceId spreadHz;
      if (spread) {
        Result<DeviceId> hz = detunedIn(m, "Spread", c, "Globals/SpreadAmount", 10.0, [](double x) { return x / 10.0; }, {-1.0, 1.0});
        if (!hz) return std::move(hz).error();
        spreadHz = *hz;
      }

      constexpr char kNames[] = {'A', 'B', 'C', 'D'};
      std::array<bool, 4> plays{};
      std::array<DeviceId, 4> envelopeGroup, accumulator;
      std::map<double, DeviceId> velocityGain;  // by VelScale: one for the oscillators that have the same
      for (size_t i = 0; i < 4; ++i) {
        const std::string o = "Operator." + std::to_string(i) + "/", n = std::string(" ") + kNames[i];
        accumulator[i] = member(m, "Phase Accumulator" + n);
        envelopeGroup[i] = member(m, "Envelope" + n);
        const DeviceId waveGroup = member(m, "Wavetable" + n);
        const DeviceId envelope = engineOf(envelopeGroup[i], "envelope"), wave = engineOf(waveGroup, "wavetable");
        const double volume0 = i == 0 ? 1.0 : 0.0;
        plays[i] = d.param(o + "IsOn", 1.0) >= 0.5 && (level(d.param(o + "Volume", volume0)) > 0.0 || moved(o + "Volume"));
        std::optional<std::vector<float>> cycle = plays[i] ? operatorCycle(d, o) : std::vector<float>{};
        if (!cycle) plays[i] = false, lost.insert("noise (that oscillator is silent)");
        if (plays[i] && d.param(o + "Tune/FixedFrequencyOn", 0.0) >= 0.5) plays[i] = false, lost.insert("fixed frequencies (that oscillator is silent)");
        if (!plays[i]) {
          silent.push_back(o);
          if (i == 0) PQ_DOC_TRY(bindMeta(envelope, "envelope", "amount", none, "", 0.0, same));
          continue;  // (B, C and D start at Level 0: not compiled)
        }
        // Pitch.
        if (spread) {
          const DeviceId hz = member(m, "x coarse" + n);
          PQ_DOC_TRY(cutWires([&](const Wire& w) { return w.from == m && w.to == hz; }));
          PQ_DOC_TRY(joinWire(spreadHz, "out", hz, "a"));
        }
        {
          const DeviceId coarse = member(m, "Coarse" + n);
          dsp::Curve cv = dsp::curvePreset(dsp::CurvePreset::Linear, 0.5, 48.0);
          cv.step = 0.5;
          cv.digits = 1;
          PQ_DOC_TRY(take(SetParamCurve{coarse, std::string(kValueParam), cv, true}));
          PQ_DOC_TRY(bind(m, "Coarse" + n, c, o + "Tune/Coarse", 1.0, [](double x) { return x < 0.5 ? 0.5 : std::round(x); }));
          auto fine = [](double x) { return 1200.0 * std::log2(1.0 + std::max(x, 0.0) / 1000.0); };
          const bool env = pitchEnv.valid() && d.param(o + "PitchEnvOn", 1.0) >= 0.5;
          const double rest = env ? pf.base * pitchBy : 0.0;
          if (moved("Globals/Transpose")) {
            const double f = fine(d.param(o + "Tune/Fine", 0.0));
            PQ_DOC_TRY(bind(accumulator[i], "Pitch", c, "Globals/Transpose", 0.0, [&](double st) { return 100.0 * st + f + rest; }));
          } else {
            const double st = d.param("Globals/Transpose", 0.0);
            PQ_DOC_TRY(bind(accumulator[i], "Pitch", c, o + "Tune/Fine", 0.0, [&](double x) { return 100.0 * st + fine(x) + rest; }));
          }
          if (env) {
            const DeviceId pitch = member(accumulator[i], "Pitch");
            const dsp::Curve* pc = findDevice(*sc.snap, pitch).device->curve(kValueParam);
            EditResult w = connectDepthWire(*sc.snap, ids, pitchEnv, std::string(kMainPort), pitch, std::string(kValueParam),
                                            pf.span * pitchBy / (pc->max - pc->min), false);
            PQ_DOC_TRY(takeAll(w));
          }
        }
        // Wave.
        PQ_DOC_TRY(bindMeta(wave, "wavetable", "phase", c, o + "Phase", 0.0, [](double x) { return x / 100.0; }));
        if (!cycle->empty()) {
          meta::WavetableData table;
          table.keyframes.push_back(meta::WavetableKeyframe{0.0f, std::move(*cycle), {}});
          table.frames = 1;
          EditResult r = setMetaData(*sc.snap, wave, "", "wavetable", meta::wavetableData(table));
          PQ_DOC_TRY(takeAll(r));
          if (d.param(o + "UserHarmonics/ExpansionMode", 0.0) >= 0.5) lost.insert("a user wave's expansion past its partials");
        }
        // Envelope and level: its peak is part of the level.
        const std::string at = o + "Envelope/";
        EnvelopeFit f = fitEnvelope(level(d.param(at + "AttackLevel", 0.0)), level(d.param(at + "DecayLevel", 1.0)),
                                    level(d.param(at + "SustainLevel", 1.0)), 0.0);
        if (level(d.param(at + "ReleaseLevel", 0.0)) > 0.0) f.exact = false;
        PQ_DOC_TRY(envelopeOn(envelope, at, f));
        const double by = f.span * (algorithm.to[i] == kOperatorToOut ? 1.0 : kOperatorFmCycles);
        auto strength = [&](double x) { return level(x) * by; };
        if (i == 0) {
          PQ_DOC_TRY(bindMeta(envelope, "envelope", "amount", c, o + "Volume", 1.0, strength));
        } else {
          if (algorithm.to[i] != kOperatorToOut)
            PQ_DOC_TRY(take(SetParamCurve{member(m, "Level" + n), std::string(kValueParam),
                                          dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, kOperatorFmCycles), true}));
          PQ_DOC_TRY(bind(m, "Level" + n, c, o + "Volume", 0.0, strength));
        }
        // Velocity: a gain before the envelope, so that the Envelope stays what ends the voice.
        if (const double by100 = std::clamp(d.param(o + "VelScale", 0.0) / 100.0, -1.0, 1.0); by100 != 0.0) {
          DeviceId& gain = velocityGain[by100];
          if (!gain.valid()) {
            Result<DeviceId> g = velocityGainIn(m, by100);
            if (!g) return std::move(g).error();
            gain = *g;
          }
          Result<DeviceId> x = atomIn(m, "mul", "x velocity" + n);
          if (!x) return std::move(x).error();
          PQ_DOC_TRY(cutWires([&](const Wire& w) { return w.from == waveGroup && w.to == envelopeGroup[i]; }));
          PQ_DOC_TRY(joinWire(waveGroup, kMainPort, *x, "a"));
          PQ_DOC_TRY(joinWire(gain, "out", *x, "b"));
          PQ_DOC_TRY(joinWire(*x, "out", envelopeGroup[i], kMainPort));
        }
        namedLosses(d, o, kOperatorOscillatorLosses, lost);
        for (const AlsLoss& l : kOperatorOscillatorLosses) silent.push_back(o + l.path);
      }
      if (moved("Lfo/LfoOn") || (d.param("Lfo/LfoOn", 0.0) >= 0.5 && (d.param("Lfo/LfoAmount", 0.0) > 0.0 || moved("Lfo/LfoAmount")))) lost.insert("the LFO");
      silent.push_back("Lfo/");  // (named whole)
      for (const auto& [section, on] : {std::pair{"PitchEnv/", "PitchEnv/PitchEnvOn"}, std::pair{"Filter/", "Filter/OnOff"}})
        if (d.param(on, 0.0) < 0.5 && !moved(on)) silent.push_back(section);
      if (pf.span != 0.0 && d.param("PitchEnv/ModDst/Connection", 0.0) != 0.0 && d.param("PitchEnv/ModDst/Amount", 0.0) != 0.0)
        lost.insert("the pitch envelope's second target");

      // (A cable into a knob is its left channel, unless the knob takes both: model.h kValueStereoSetting.)
      if (spread)
        for (size_t j = 0; j < 3; ++j)
          if (plays[j] && std::any_of(algorithm.to.begin(), algorithm.to.end(), [&](uint8_t to) { return (to & (1u << j)) != 0; }))
            PQ_DOC_TRY(take(SetDeviceSetting{member(accumulator[j], "Phase"), std::string(kValueStereoSetting), 1.0}));
      // The algorithm: ours is Live's first. The carriers into the filter (or the volume), summed.
      std::vector<std::pair<DeviceId, std::string>> carriers{{envelopeGroup[0], std::string(kMainPort)}};
      if (which != 0)
        for (size_t i = 1; i < 4; ++i) {
          if (!plays[i]) continue;
          const DeviceId out = member(m, std::string("x level ") + kNames[i]);
          PQ_DOC_TRY(cutWires([&](const Wire& w) { return w.from == out; }));
          for (size_t j = 0; j < 3; ++j)
            if (algorithm.to[i] & (1u << j)) PQ_DOC_TRY(joinWire(out, "out", member(accumulator[j], "Phase"), kValueParam));
          if (algorithm.to[i] & kOperatorToOut) carriers.emplace_back(out, "out");
        }
      PQ_DOC_TRY(cutWires([&](const Wire& w) { return w.to == m && w.param == kGroupOutPort; }));
      Result<DeviceId> volume = valueIn(m, "Volume", dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 2.0), 0.0);
      if (!volume) return std::move(volume).error();
      PQ_DOC_TRY(bind(m, "Volume", c, "Globals/Volume", 0.12589, level));
      Result<DeviceId> gained = atomIn(m, "mul", "x volume");
      if (!gained) return std::move(gained).error();
      PQ_DOC_TRY(joinWire(*volume, kValueOutput, *gained, "b"));
      PQ_DOC_TRY(joinWire(*gained, "out", m, kGroupOutPort));

      // The filter.
      DeviceId filter;
      if (d.param("Filter/OnOff", 0.0) >= 0.5) {
        double type = std::clamp(std::round(d.param("Filter/Type", 0.0)), 0.0, 4.0);
        if (type == 4.0) {  // Morph: low pass, band pass, high pass, notch, low pass
          const double at = std::clamp(d.param("Filter/Morph", 0.0), 0.0, 1.0) * 4.0;
          if (std::abs(at - std::round(at)) > 0.1) lost.insert("a filter between two types (the nearer one)");
          type = pick(at, {0.0, 2.0, 1.0, 3.0, 0.0});
        }
        const std::string fe = "Filter/Envelope/";
        const double amount = d.param("Filter/EnvelopeAmount", 0.0) / 100.0;
        const EnvelopeFit ff = amount != 0.0 ? fitEnvelope(d.param(fe + "AttackLevel", 0.0), d.param(fe + "DecayLevel", 0.0),
                                                           d.param(fe + "SustainLevel", 0.0), d.param(fe + "ReleaseLevel", 0.0))
                                             : EnvelopeFit{};
        const double octaves = amount * kOperatorFilterEnvOctaves, key = d.param("Filter/FrequencyKeyScale", 0.0) / 100.0;
        EqBandOptions o;
        o.name = "Filter";
        o.type = static_cast<uint32_t>(type);
        o.stages = d.param("Filter/Slope", 0.0) >= 0.5 ? 2 : 1;
        Result<DeviceId> g = pasteIn(m, eqBandBlocks(ids, o));
        if (!g) return std::move(g).error();
        filter = *g;
        PQ_DOC_TRY(bind(filter, "Frequency", c, "Filter/Frequency", 12000.0, [&](double hz) { return hz * std::exp2(octaves * ff.base); }));
        PQ_DOC_TRY(bind(filter, "Q", c, "Filter/Resonance", 0.0, resQ));
        const DeviceId cutoff = member(filter, "Frequency");
        const double travel = std::log2(1.0 + kBandMaxHz / kBandAxisHz);  // the Frequency knob's octaves (above ≈ 50 Hz)
        if (key != 0.0) {  // a note's cable into a knob moves it by its pitch from middle C: ± all of it is ± kPitchOctaves
          EditResult w = connectDepthWire(*sc.snap, ids, m, std::string(kGroupInPort), cutoff, std::string(kValueParam),
                                          key * kPitchOctaves / travel, true);
          PQ_DOC_TRY(takeAll(w));
        }
        if (octaves * ff.span != 0.0) {
          EngineModuleOptions eo;
          eo.name = "Filter Envelope";
          Result<DeviceId> e2 = pasteIn(m, engineModuleBlocks(ids, ModuleKind::Envelope, eo));
          if (!e2) return std::move(e2).error();
          PQ_DOC_TRY(envelopeOn(engineOf(*e2, "envelope"), fe, ff));
          EditResult w = connectDepthWire(*sc.snap, ids, *e2, std::string(kMainPort), cutoff, std::string(kValueParam),
                                          octaves * ff.span / travel, false);
          PQ_DOC_TRY(takeAll(w));
        }
        namedLosses(d, {}, kOperatorFilterLosses, lost);
      }
      for (const auto& [from, port] : carriers)
        PQ_DOC_TRY(filter.valid() ? joinWire(from, port, filter, kMainPort) : joinWire(from, port, *gained, "a"));
      if (filter.valid()) PQ_DOC_TRY(joinWire(filter, kMainPort, *gained, "a"));

      if (polyphony) {
        const uint32_t voices = kLiveVoices[static_cast<size_t>(std::clamp(d.param("Globals/NumVoices", 5.0), 0.0, 13.0))];
        PQ_DOC_TRY(take(SetDeviceSetting{m, std::string(kGroupVoices), static_cast<double>(voices)}));
        if (voices == 1) PQ_DOC_TRY(take(SetDeviceSetting{m, std::string(kGroupMono), 1.0}));
        if (d.param("Globals/PortamentoOn", 0.0) >= 0.5)
          PQ_DOC_TRY(take(SetDeviceSetting{m, std::string(kGroupGlide), std::max(0.0, d.param("Globals/PortamentoTime", 50.0) / 1000.0)}));
      }
      namedLosses(d, {}, kOperatorLosses, lost);
      for (const std::span<const AlsLoss> named : {std::span<const AlsLoss>(kOperatorLosses), std::span<const AlsLoss>(kOperatorFilterLosses)})
        for (const AlsLoss& l : named) silent.push_back(l.path);  // (named as what they are)
      nameLosses(d, "Operator", track, lost, silent);
      return ok();
    };

    // ---- Wavetable → our Wavetable Synth `m` ----
    // In → its oscillators (table, position, warp / fold or pulse width / sync, transpose and detune) → levels → filters → velocity
    // → the amp envelope (its Amount is Live's Volume) → Out. Live's values against ours:
    //   Unison    N copies of the note's Hz side by side (a lane cable: only the oscillators run N times), spread evenly over
    //             ± kWavetableUnisonCents · Amount, left and right in turn; merged before the filters. That is Classic; the other
    //             modes move in time or by chance, which ours has not: the same width held still, named in the report
    //   Modern    Warp → the warp Pulse Width 1:1, Fold → kWavetableFold of ours; Classic: PW and Sync. Both ASSUMED 1:1
    //   matrix    the LFOs on the positions, the velocity on the amp; the rest is named
    // A filter 1 that lets everything through (a low pass at the top, no resonance) is not made.
    auto wavetableFrom = [&](DeviceId m, const Ctx& c, bool polyphony) -> Status {
      using Port = std::pair<DeviceId, std::string>;
      const AlsDevice& d = *c.d;
      static const AlsDevice kNone;
      const Ctx none{&kNone, {}};
      std::set<std::string> lost;
      std::vector<std::string> silent;
      auto moved = [&](const std::string& path) { return d.automation.count(path) != 0 || d.macroMaps.count(path) != 0; };
      auto differs = [&](const std::string& path) { return d.param(path, 0.0) != 0.0 || moved(path); };
      auto on = [&](const std::string& path, double fallback) { return d.param(path, fallback) >= 0.5; };
      const std::string mainPort(kMainPort);

      // Unison.
      const std::string unisonAmount = "Voice_Unison_Amount";
      const long mode = std::lround(d.param("Voice_Unison_Mode", 0.0));
      size_t voices = 1;
      Port hz{m, std::string(kGroupInPort)};
      if (mode > 0 && differs(unisonAmount)) {
        voices = static_cast<size_t>(std::clamp<long>(std::lround(d.param("Voice_Unison_VoiceCount", 2.0)), 2, 8));
        std::vector<double> parts;
        for (size_t i = 0; i < voices; ++i) parts.push_back(-1.0 + 2.0 * static_cast<double>(i) / static_cast<double>(voices - 1));
        Result<DeviceId> wide = detunedIn(m, "Unison", c, unisonAmount, kWavetableUnisonCents, [](double x) { return kWavetableUnisonCents * x; }, parts);
        if (!wide) return std::move(wide).error();
        hz = {*wide, "out"};
        if (mode > 1) {
          constexpr const char* kModes[] = {"Shimmer", "Noise", "Phase Sync", "Position Spread", "Random Note"};
          lost.insert(std::string("the unison mode ") + kModes[std::min(mode - 2, 4L)] + " (as much detune, held still, instead)");
        }
      } else {
        silent.push_back("Voice_Unison_");
      }

      // The oscillators; each one's sound (one channel, a stereo pair for its pan, or a lane a unison voice).
      const DeviceId osc1 = member(m, "Osc"), envelopeGroup = member(m, "Envelope");
      std::array<DeviceId, 2> pitch{osc1, {}}, wave{member(m, "Wavetable"), {}};
      PQ_DOC_TRY(cutWires([&](const Wire& w) { return (w.from == m && w.to == osc1) || (w.from == wave[0] && w.to == envelopeGroup); }));
      std::array<bool, 2> plays{};
      std::array<std::optional<Port>, 2> sound;
      for (size_t i = 0; i < 2; ++i) {
        const std::string k = std::to_string(i + 1), o = "Voice_Oscillator" + k + "_";
        plays[i] = on(o + "On", i == 0 ? 1.0 : 0.0) && (d.param(o + "Gain", 1.0) > 0.0 || moved(o + "Gain"));
        if (!plays[i]) {
          if (!moved(o + "On")) silent.push_back(o);
          continue;
        }
        if (i == 1) {
          PhaseAccumulatorOptions po;
          po.name = "Osc 2";
          Result<DeviceId> g = pasteIn(m, phaseAccumulatorBlocks(ids, po));
          if (!g) return std::move(g).error();
          pitch[1] = *g;
          EngineModuleOptions eo;
          eo.name = "Wavetable 2";
          Result<DeviceId> w = pasteIn(m, engineModuleBlocks(ids, ModuleKind::Wavetable, eo));
          if (!w) return std::move(w).error();
          wave[1] = *w;
          PQ_DOC_TRY(joinWire(pitch[1], mainPort, wave[1], mainPort));
        }
        PQ_DOC_TRY(joinWire(hz.first, hz.second, pitch[i], mainPort));
        // Pitch: the first of its three parts that moves is the knob's, the others are in it.
        const std::array<std::string, 3> parts{o + "Pitch_Transpose", o + "Pitch_Detune", "Voice_Global_Transpose"};
        const auto lead = std::find_if(parts.begin(), parts.end(), moved);
        const std::string& by = lead != parts.end() ? *lead : parts[0];
        double rest = 0.0;
        for (const std::string& part : parts)
          if (part != by) rest += d.param(part, 0.0);
        PQ_DOC_TRY(bind(pitch[i], "Pitch", c, by, 0.0, [&](double st) { return 100.0 * (st + rest); }));
        // Table, position, effects.
        const DeviceId engine = engineOf(wave[i], "wavetable");
        std::string instead;
        const meta::WavetableData table = tableFor(d.tables[i], instead);
        if (!instead.empty()) lost.insert("the table " + d.tables[i] + " (our " + instead + " instead)");
        EditResult data = setMetaData(*sc.snap, engine, "", "wavetable", meta::wavetableData(table));
        PQ_DOC_TRY(takeAll(data));
        PQ_DOC_TRY(bindMeta(engine, "wavetable", "position", c, o + "Wavetables_WavePosition", 0.0, same));
        const std::string e1 = o + "Effects_Effect1", e2 = o + "Effects_Effect2";
        const long effect = std::lround(d.param(o + "Effects_EffectMode", 0.0));  // none, FM, Classic, Modern
        if (effect >= 2) {
          if (differs(e1)) {
            EditResult w = setMetaSetting(*sc.snap, engine, "", "wavetable", "warpMode", static_cast<double>(dsp::WarpMode::PulseWidth));
            PQ_DOC_TRY(takeAll(w));
          }
          PQ_DOC_TRY(bindMeta(engine, "wavetable", "warp", c, e1, 0.0, same));
          if (effect == 2) PQ_DOC_TRY(bindMeta(engine, "wavetable", "sync", c, e2, 0.0, same));
          else PQ_DOC_TRY(bindMeta(engine, "wavetable", "fold", c, e2, 0.0, [](double x) { return kWavetableFold * x; }));
        } else {
          if (effect == 1 && differs(e2)) lost.insert("the FM effect of an oscillator");
          silent.push_back(o + "Effects_");
        }
        // Level and pan (a balance: the other side falls in proportion).
        sound[i] = Port{wave[i], mainPort};
        if (d.param(o + "Gain", 1.0) != 1.0 || moved(o + "Gain")) {
          Result<DeviceId> v = valueIn(m, "Osc " + k + " Level", dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 2.0), 1.0);
          if (!v) return std::move(v).error();
          PQ_DOC_TRY(bind(m, "Osc " + k + " Level", c, o + "Gain", 1.0, same));
          Result<DeviceId> x = atomIn(m, "mul", "x osc level " + k);
          if (!x) return std::move(x).error();
          PQ_DOC_TRY(joinWire(sound[i]->first, sound[i]->second, *x, "a"));
          PQ_DOC_TRY(joinWire(*v, kValueOutput, *x, "b"));
          sound[i] = Port{*x, "out"};
        }
        if (const double pan = std::clamp(d.param(o + "Pan", 0.0), -1.0, 1.0); pan != 0.0) {
          const auto wide = static_cast<uint32_t>(std::max<size_t>(voices, 2));
          const double left = std::min(1.0, 1.0 - pan), right = std::min(1.0, 1.0 + pan);
          std::vector<double> gains;
          for (uint32_t lane = 0; lane < wide; ++lane) {
            const LaneEar ear = laneEar(wide, lane);
            gains.push_back(ear == LaneEar::Left ? left : ear == LaneEar::Right ? right : 0.5 * (left + right));
          }
          Result<Port> each = channelsIn(m, gains);
          if (!each) return std::move(each).error();
          Result<DeviceId> x = atomIn(m, "mul", "x pan " + k);
          if (!x) return std::move(x).error();
          PQ_DOC_TRY(joinWire(sound[i]->first, sound[i]->second, *x, "a"));
          PQ_DOC_TRY(joinWire(each->first, each->second, *x, "b"));
          sound[i] = Port{*x, "out"};
        }
      }
      // The sub oscillator: a sine 0, 1 or 2 octaves down, in the middle.
      std::vector<Port> sub;
      if (on("Voice_SubOscillator_On", 0.0)) {
        PhaseAccumulatorOptions po;
        po.name = "Sub";
        Result<DeviceId> g = pasteIn(m, phaseAccumulatorBlocks(ids, po));
        if (!g) return std::move(g).error();
        EngineModuleOptions eo;
        eo.name = "Sub Wave";
        Result<DeviceId> w = pasteIn(m, engineModuleBlocks(ids, ModuleKind::Wavetable, eo));
        if (!w) return std::move(w).error();
        EditResult data = setMetaData(*sc.snap, engineOf(*w, "wavetable"), "", "wavetable", meta::wavetableDefaultData());
        PQ_DOC_TRY(takeAll(data));
        const double st = d.param("Voice_Global_Transpose", 0.0);
        PQ_DOC_TRY(bind(*g, "Pitch", c, "Voice_SubOscillator_Transpose", 1.0, [&](double octaves) { return 100.0 * st - 1200.0 * std::round(octaves); }));
        Result<DeviceId> v = valueIn(m, "Sub Level", dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 2.0), 0.5);
        if (!v) return std::move(v).error();
        PQ_DOC_TRY(bind(m, "Sub Level", c, "Voice_SubOscillator_Gain", 0.50118, same));
        Result<DeviceId> x = atomIn(m, "mul", "x sub level");
        if (!x) return std::move(x).error();
        PQ_DOC_TRY(joinWire(m, kGroupInPort, *g, mainPort));
        PQ_DOC_TRY(joinWire(*g, mainPort, *w, mainPort));
        PQ_DOC_TRY(joinWire(*w, mainPort, *x, "a"));
        PQ_DOC_TRY(joinWire(*v, kValueOutput, *x, "b"));
        sub.emplace_back(*x, "out");
        if (differs("Voice_SubOscillator_Tone")) lost.insert("the Tone of the sub oscillator");
      } else if (!moved("Voice_SubOscillator_On")) {
        silent.push_back("Voice_SubOscillator_");
      }

      // The matrix. Our own LFO depths are off first (a saved default could have them on).
      std::vector<DeviceId> depths;
      for (const DevicePtr& x : findTrackPtr(*sc.snap, trackOfDevice(m))->devices)
        if (x->group == m && x->name == "Depth" && isValueDevice(*x)) depths.push_back(x->id);
      for (const DeviceId x : depths) PQ_DOC_TRY(take(SetDeviceParam{x, std::string(kValueParam), 0.0}));
      double velocity = 0.0;
      std::array<bool, 2> lfoUsed{};
      for (const auto& [path, amount] : d.params) {
        constexpr std::string_view kMatrix = "Matrix/";
        if (!path.starts_with(kMatrix) || amount == 0.0) continue;
        const size_t slash = path.rfind('/');
        const std::string to = path.substr(kMatrix.size(), slash - kMatrix.size());
        const int from = std::clamp(std::atoi(path.c_str() + slash + 1), 0, kWavetableSources - 1);
        if ((to.starts_with("Osc 1") && !plays[0]) || (to.starts_with("Osc 2") && !plays[1]) || (to.starts_with("Sub") && sub.empty()) ||
            (to.starts_with("Filter 1") && !on("Voice_Filter1_On", 1.0)) || (to.starts_with("Filter 2") && !on("Voice_Filter2_On", 0.0)))
          continue;
        if (to == "Amp" && from == 5) {
          velocity = std::clamp(amount, -1.0, 1.0);
        } else if ((from == 3 || from == 4) && (to == "Osc 1 Pos" || to == "Osc 2 Pos")) {
          const size_t i = static_cast<size_t>(from - 3);
          const std::string k = std::to_string(i + 1), l = "Voice_Modulators_Lfo" + k + "_";
          const DeviceId shape = member(m, "LFO " + k + " Shape");
          if (!lfoUsed[i]) {
            lfoUsed[i] = true;
            PQ_DOC_TRY(bind(member(m, "LFO " + k), "Frequency", c, l + "Time_Rate", 1.0, same));
            const long type = std::lround(d.param(l + "Shape_Type", 0.0));  // sine, triangle, saw, square (the order ASSUMED), chance
            if (type > 3) lost.insert("an LFO that moves by chance (a sine instead)");
            meta::WavetableData one = liveBasicShapes();
            one.keyframes = {one.keyframes[static_cast<size_t>(type < 0 || type > 3 ? 0 : type)]};
            one.keyframes[0].position = 0.0f;
            one.gaps.clear();
            one.frames = 1;
            one.name.clear();
            EditResult data = setMetaData(*sc.snap, engineOf(shape, "wavetable"), "", "wavetable", meta::wavetableData(one));
            PQ_DOC_TRY(takeAll(data));
            namedLosses(d, l, kWavetableLfoLosses, lost);
          }
          EditResult w = connectDepthWire(*sc.snap, ids, shape, mainPort, engineOf(wave[to == "Osc 1 Pos" ? 0 : 1], "wavetable"), "position",
                                          amount * d.param(l + "Shape_Amount", 1.0), true);
          PQ_DOC_TRY(takeAll(w));
        } else if (from == 7 || from == 8 || from == 9 || from == 11 || from == 12) {
          lost.insert("what its matrix gives pitch bend, pressure, mod wheel and slide");
        } else {
          lost.insert(std::string("the modulation ") + kWavetableSource[from] + " to " + to);
        }
      }
      for (size_t i = 0; i < 2; ++i) {
        const std::string l = "Voice_Modulators_Lfo" + std::to_string(i + 1) + "_";
        if (!lfoUsed[i]) silent.push_back(l);
        for (const AlsLoss& x : kWavetableLfoLosses) silent.push_back(l + x.path);
      }
      silent.push_back("Voice_Modulators_Envelope2_");  // (what they move is named)
      silent.push_back("Voice_Modulators_Envelope3_");

      // The filters.
      const long routing = std::lround(d.param("Voice_Global_FilterRouting", 0.0));  // serial, parallel, split
      auto filterOf = [&](int i) -> Result<DeviceId> {
        const std::string f = "Voice_Filter" + std::to_string(i) + "_";
        if (!on(f + "On", i == 1 ? 1.0 : 0.0)) {
          if (!moved(f + "On")) silent.push_back(f);
          return DeviceId{};
        }
        double type = std::clamp(std::round(d.param(f + "Type", 0.0)), 0.0, 4.0);
        if (type == 0.0 && routing == 0 && d.param(f + "Frequency", 20480.0) >= 20000.0 && d.param(f + "Resonance", 0.0) < 0.01 &&
            !moved(f + "Frequency") && !moved(f + "Resonance"))
          return DeviceId{};
        if (type == 4.0) {  // Morph: low pass, band pass, high pass, notch, low pass
          const double at = std::clamp(d.param(f + "Morph", 0.0), 0.0, 1.0) * 4.0;
          if (std::abs(at - std::round(at)) > 0.1) lost.insert("a filter between two types (the nearer one)");
          type = pick(at, {0.0, 2.0, 1.0, 3.0, 0.0});
        }
        EqBandOptions eq;
        eq.name = "Filter " + std::to_string(i);
        eq.type = static_cast<uint32_t>(type);
        eq.stages = on(f + "Slope", 0.0) ? 2 : 1;
        Result<DeviceId> g = pasteIn(m, eqBandBlocks(ids, eq));
        if (!g) return g;
        PQ_DOC_TRY(bind(*g, "Frequency", c, f + "Frequency", 20480.0, same));
        PQ_DOC_TRY(bind(*g, "Q", c, f + "Resonance", 0.0, resQ));
        namedLosses(d, f, kWavetableFilterLosses, lost);
        for (const AlsLoss& l : kWavetableFilterLosses) silent.push_back(f + l.path);
        return g;
      };
      Result<DeviceId> f1 = filterOf(1), f2 = filterOf(2);
      if (!f1) return std::move(f1).error();
      if (!f2) return std::move(f2).error();
      // Oscillators → one signal each way they go: the unison's lanes merged to left and right there.
      auto merged = [&](std::vector<Port> from) -> Result<std::vector<Port>> {
        if (voices < 3 || from.empty()) return from;
        LaneModuleOptions lo;
        lo.lanes = static_cast<uint32_t>(voices);
        Result<DeviceId> g = pasteIn(m, laneModuleBlocks(ids, LaneModule::Merge, lo));
        if (!g) return std::move(g).error();
        for (const Port& x : from) PQ_DOC_TRY(joinWire(x.first, x.second, *g, mainPort));
        return std::vector<Port>{{*g, mainPort}};
      };
      // `from` through filter `f` (none: past it).
      auto through = [&](const std::vector<Port>& from, DeviceId f) -> Result<std::vector<Port>> {
        if (!f.valid() || from.empty()) return from;
        for (const Port& x : from) PQ_DOC_TRY(joinWire(x.first, x.second, f, mainPort));
        return std::vector<Port>{{f, mainPort}};
      };
      std::array<std::vector<Port>, 2> way;  // (Split: oscillator 1 and the sub into filter 1, oscillator 2 into filter 2)
      for (size_t i = 0; i < 2; ++i)
        if (sound[i]) way[routing == 2 ? i : 0].push_back(*sound[i]);
      for (std::vector<Port>& w : way) {
        Result<std::vector<Port>> one = merged(std::move(w));
        if (!one) return std::move(one).error();
        w = std::move(*one);
      }
      way[0].insert(way[0].end(), sub.begin(), sub.end());
      if (routing == 1 && f1->valid() && f2->valid()) way[1] = way[0];
      Result<std::vector<Port>> a = through(way[0], *f1);
      if (!a) return std::move(a).error();
      std::vector<Port> ends = std::move(*a);
      if (routing == 0 || (routing == 1 && !f1->valid())) {
        Result<std::vector<Port>> b = through(ends, *f2);
        if (!b) return std::move(b).error();
        ends = std::move(*b);
      } else if (!way[1].empty()) {
        Result<std::vector<Port>> b = through(way[1], *f2);
        if (!b) return std::move(b).error();
        ends.insert(ends.end(), b->begin(), b->end());
      }

      // Velocity, then the amp envelope: last, so that it is what ends the voice.
      DeviceId last = envelopeGroup;
      std::string lastPort = mainPort;
      if (velocity != 0.0) {
        Result<DeviceId> gain = velocityGainIn(m, velocity);
        if (!gain) return std::move(gain).error();
        Result<DeviceId> x = atomIn(m, "mul", "x velocity");
        if (!x) return std::move(x).error();
        PQ_DOC_TRY(joinWire(*gain, "out", *x, "b"));
        PQ_DOC_TRY(joinWire(*x, "out", envelopeGroup, mainPort));
        last = *x, lastPort = "a";
      }
      for (const Port& x : ends) PQ_DOC_TRY(joinWire(x.first, x.second, last, lastPort));
      const DeviceId env = engineOf(envelopeGroup, "envelope");
      const std::string amp = "Voice_Modulators_AmpEnvelope_";  // (seconds, the sustain linear)
      PQ_DOC_TRY(bindMeta(env, "envelope", "attack", c, amp + "Times_Attack", 0.001, same));
      PQ_DOC_TRY(bindMeta(env, "envelope", "decay", c, amp + "Times_Decay", 0.6, same));
      PQ_DOC_TRY(bindMeta(env, "envelope", "sustain", c, amp + "Sustain", 0.50118, same));
      PQ_DOC_TRY(bindMeta(env, "envelope", "release", c, amp + "Times_Release", 0.6, same));
      if (ends.empty()) PQ_DOC_TRY(bindMeta(env, "envelope", "amount", none, "", 0.0, same));  // (every oscillator off: the envelope alone is a signal)
      else PQ_DOC_TRY(bindMeta(env, "envelope", "amount", c, "Volume", 0.35481, same));

      if (polyphony) {
        const bool poly = on("MonoPoly", 1.0);
        const auto count = static_cast<double>(std::clamp<long>(2 + std::lround(d.param("PolyVoices", 6.0)), 2, 8));  // (a menu of 2 … 8)
        PQ_DOC_TRY(take(SetDeviceSetting{m, std::string(kGroupVoices), poly ? count : 1.0}));
        if (!poly) PQ_DOC_TRY(take(SetDeviceSetting{m, std::string(kGroupMono), 1.0}));
        if (d.param("Voice_Global_Glide", 0.0) > 0.0) PQ_DOC_TRY(take(SetDeviceSetting{m, std::string(kGroupGlide), d.param("Voice_Global_Glide", 0.0)}));
      }
      namedLosses(d, {}, kWavetableLosses, lost);
      for (const AlsLoss& l : kWavetableLosses) silent.push_back(l.path);
      nameLosses(d, "Wavetable", trackOfDevice(m), lost, silent);
      return ok();
    };

    // The sidechain of a device that has become module `m`: its Sidechain section's controls, and the cable for later.
    auto sidechainOf = [&](DeviceId m, const Ctx& c) -> Status {
      const AlsDevice& d = *c.d;
      if (d.sidechainTrack < 0) return ok();
      const DeviceId section = memberIf(m, [](const Device& x) { return isGroupDevice(x) && x.name == "Sidechain"; });
      if (!section.valid()) return ok();
      const DeviceId home = findDevice(*sc.snap, section).device->group;  // the module, or its Envelope Follower
      const DeviceId on = memberIf(home, [](const Device& x) { return isValueDevice(x) && x.name == "Sidechain"; });
      const DeviceId mix = memberIf(home, [](const Device& x) { return isValueDevice(x) && x.name == "Mix" && !isGroupMixBlock(x); });
      if (mix.valid()) {
        const dsp::Curve cv = *findDevice(*sc.snap, mix).device->curve(kValueParam);
        PQ_DOC_TRY(take(SetDeviceParam{mix, std::string(kValueParam), dsp::curvePosition(cv, std::clamp(d.param("SideChain/DryWet", 1.0), 0.0, 1.0), 0.0)}));
      }
      PQ_DOC_TRY(bind(home, "Listen", c, "SideListen", 0.0, same));
      PQ_DOC_TRY(bind(section, "Gain", c, "SideChain/RoutedInput/Volume", 1.0, dbOf));
      const std::string eq = d.params.count("SideChainEq_On") ? "SideChainEq_" : "SideChainEq/";
      PQ_DOC_TRY(bind(section, "EQ On", c, eq + "On", 0.0, same));
      // Low shelf, bell, high shelf, low pass, band pass, high pass (5, Live's default, is the high pass; the others from memory).
      PQ_DOC_TRY(bind(section, "Type", c, eq + "Mode", 5.0, [&](double x) { return pick(x, {5.0, 4.0, 6.0, 0.0, 2.0, 1.0}); }));
      PQ_DOC_TRY(bind(section, "Frequency", c, eq + "Freq", 200.0, same));
      PQ_DOC_TRY(bind(section, "Q", c, eq + "Q", 0.7071, same));
      const DeviceId band = member(section, "EQ");
      if (band.valid()) PQ_DOC_TRY(bind(band, "Gain", c, eq + "Gain", 0.0, same));
      keys.push_back(Key{&d, m, section, std::string(kMainPort), on});
      return ok();
    };

    std::function<Result<bool>(const Target&, const AlsDevice&, const Rack&)> place;
    // `devices` into `t` in their order; a device that does not map (or whose mapping fails: the import goes on
    // without it) is named in the report.
    // The track has no instrument (a rack's chain or a drum pad on it) in `d`'s place: named in the report.
    auto silentWithout = [&](const Target& t, const AlsDevice& d) {
      if (t.midi && playsNotes(d))
        rep.missingInstruments.push_back(findTrackPtr(*sc.snap, t.track)->name + " (" + (d.pluginName.empty() ? d.name : d.pluginName) + ")");
    };
    auto placeAll = [&](const Target& t, std::span<const AlsDevice> devices, const Rack& rack) -> Status {
      for (const AlsDevice& d : devices) {
        const Snapshot snap0 = sc.snap;
        const size_t done0 = sc.done.size();
        const uint32_t lanes0 = rep.automationLanes, dev0 = rep.deviceAutomation, skipA0 = rep.skippedAutomation,
                       maps0 = rep.macroMappings, skipM0 = rep.skippedMacroMappings;
        const size_t silent0 = rep.missingInstruments.size();
        const size_t states0 = rep.pluginStates.size(), missing0 = rep.missingPlugins.size(), devices0 = rep.devices,
                     notes0 = rep.notes_.size(), samples0 = rep.missingSamples.size(), keys0 = keys.size();
        const size_t table0 = samplesAdded.size(), losses0 = lossesNamed.size();
        Result<bool> placed = place(t, d, rack);
        if (placed && *placed) continue;
        // Not placed: whatever it began is undone (the report's counts too).
        sc.snap = snap0;
        sc.done.resize(done0);
        rep.automationLanes = lanes0, rep.deviceAutomation = dev0, rep.skippedAutomation = skipA0;
        rep.macroMappings = maps0, rep.skippedMacroMappings = skipM0;
        rep.pluginStates.resize(states0);
        rep.missingPlugins.resize(missing0);
        rep.devices = static_cast<uint32_t>(devices0);
        rep.notes_.resize(notes0);
        rep.missingSamples.resize(samples0);
        rep.missingInstruments.resize(silent0);
        keys.erase(keys.begin() + static_cast<std::ptrdiff_t>(keys0), keys.end());
        for (; samplesAdded.size() > table0; samplesAdded.pop_back()) samples.erase(samplesAdded.back());
        for (; lossesNamed.size() > losses0; lossesNamed.pop_back()) {
          std::vector<std::string>& tracks = lossesNamed.back()->second;
          tracks.pop_back();
          if (tracks.empty()) without.erase(lossesNamed.back());
        }
        const std::string label = d.pluginName.empty() ? d.name : d.name + " (" + d.pluginName + ")";
        if (!placed) rep.notes_.push_back(d.name + " was not imported: " + placed.error().message);
        else ++skipped[label];
        silentWithout(t, d);
      }
      return ok();
    };

    place = [&](const Target& t, const AlsDevice& d, const Rack& rack) -> Result<bool> {
      const std::string& n = d.name;
      const Ctx c{&d, rack};
      const bool isOn = d.on && !t.off;
      DeviceId m;
      if (n == "StereoGain") {
        PQ_DOC_TRY(add(t, "utility", m));
        // An old set's Utility (LegacyMode) has its gain in LegacyGain, in dB; Gain, linear, then stays 1.
        if (d.param("LegacyMode", 0.0) >= 0.5) PQ_DOC_TRY(bind(m, "Gain", c, "LegacyGain", 0.0, same));
        else PQ_DOC_TRY(bind(m, "Gain", c, "Gain", 1.0, dbOf));
        // Live: Left, Stereo, Right, Swap; ours: Stereo, Left, Right, Swap.
        PQ_DOC_TRY(bind(m, "Channel Mode", c, "ChannelMode", 1.0, [&](double x) { return pick(x, {1.0, 0.0, 2.0, 3.0}); }));
        PQ_DOC_TRY(bind(m, "Width", c, "StereoWidth", 1.0, same));
        PQ_DOC_TRY(bind(m, "Balance", c, "Balance", 0.0, same));
        PQ_DOC_TRY(bind(m, "Mono", c, "Mono", 0.0, same));
        PQ_DOC_TRY(bind(m, "Mute", c, "Mute", 0.0, same));
        PQ_DOC_TRY(bind(m, "Phase L", c, "PhaseInvertL", 0.0, same));
        PQ_DOC_TRY(bind(m, "Phase R", c, "PhaseInvertR", 0.0, same));
      } else if (n == "Eq8") {
        PQ_DOC_TRY(add(t, "eq", m));
        // Our EQ's default bands go; each band Live has on comes as one of ours (its Mode: the type, a cut's slope the
        // stages). Mode, before there are bands (the first switch from Stereo copies chain A into an empty B): Stereo plays
        // chain A alone; in L/R and M/S ParameterA is the left / mid, our chain A, and ParameterB the right / side, B.
        std::vector<DeviceId> old;
        for (const DevicePtr& x : findDevice(*sc.snap, m).track->devices)
          if (x->name.rfind("Band ", 0) == 0 && groupContains(findDevice(*sc.snap, m).track->devices, m, x->id)) old.push_back(x->id);
        for (const DeviceId b : old) {
          EditResult rb = removeBand(*sc.snap, ids, b);
          PQ_DOC_TRY(takeAll(rb));
        }
        const auto eqMode = static_cast<EqMode>(std::clamp<long>(std::lround(d.param("Mode", 0.0)), 0, 2));
        if (eqMode != EqMode::Stereo) {
          EditResult em = setEqMode(*sc.snap, ids, m, eqMode);
          PQ_DOC_TRY(takeAll(em));
        }
        struct Mode {
          uint32_t type, stages;
        };
        constexpr Mode kModes[] = {{1, 4}, {1, 1}, {5, 1}, {4, 1}, {3, 1}, {6, 1}, {0, 1}, {0, 4}};
        // Scale multiplies every band's gain. (Automated or mapped itself, it moves the gains nothing else moves.)
        const double scale = d.param("Scale", 1.0);
        for (int i = 0; i < 16; ++i) {
          const uint32_t chain = static_cast<uint32_t>(i / 8);
          if (chain == 1 && eqMode == EqMode::Stereo) break;
          const std::string b = "Bands." + std::to_string(i % 8) + (chain == 0 ? "/ParameterA/" : "/ParameterB/");
          if (d.param(b + "IsOn", 0.0) < 0.5) continue;
          const Mode md = kModes[std::clamp<long>(std::lround(d.param(b + "Mode", 3.0)), 0, 7)];
          const double gain = d.param(b + "Gain", 0.0);
          EditResult ab = addBand(*sc.snap, ids, m, chain, md.type, d.param(b + "Freq", 1000.0), gain * scale);
          if (!ab) return std::move(ab).error();
          const DeviceId band = ab->devices.empty() ? DeviceId{} : ab->devices.front();
          PQ_DOC_TRY(takeAll(ab));
          if (!band.valid()) continue;
          PQ_DOC_TRY(bind(band, "Frequency", c, b + "Freq", 1000.0, same));
          const bool moved = d.automation.count(b + "Gain") != 0 || d.macroMaps.count(b + "Gain") != 0;
          if (moved || gain == 0.0) PQ_DOC_TRY(bind(band, "Gain", c, b + "Gain", 0.0, [scale](double db) { return db * scale; }));
          else if (bandTypeHasGain(md.type)) PQ_DOC_TRY(bind(band, "Gain", c, "Scale", 1.0, [gain](double by) { return gain * by; }));
          PQ_DOC_TRY(bind(band, "Q", c, b + "Q", 0.7071, same));
          if (md.stages != 1) {
            EditResult st = setBandStages(*sc.snap, band, md.stages);
            PQ_DOC_TRY(takeAll(st));
          }
        }
        PQ_DOC_TRY(bind(m, "Output", c, "GlobalGain", 0.0, same));
      } else if (n == "FilterEQ3") {
        // (Live's EQ Three, by its documented parameter names — no set of ours had one to check against.)
        PQ_DOC_TRY(add(t, "eq_three", m));
        PQ_DOC_TRY(bind(m, "Low", c, "GainLo", 1.0, dbOf));
        PQ_DOC_TRY(bind(m, "Mid", c, "GainMid", 1.0, dbOf));
        PQ_DOC_TRY(bind(m, "High", c, "GainHi", 1.0, dbOf));
        auto kill = [](double on) { return on >= 0.5 ? 0.0 : 1.0; };
        PQ_DOC_TRY(bind(m, "Kill Low", c, "LowOn", 1.0, kill));
        PQ_DOC_TRY(bind(m, "Kill Mid", c, "MidOn", 1.0, kill));
        PQ_DOC_TRY(bind(m, "Kill High", c, "HighOn", 1.0, kill));
        PQ_DOC_TRY(bind(m, "FreqLow", c, "FreqLo", 250.0, same));
        PQ_DOC_TRY(bind(m, "FreqHigh", c, "FreqHi", 2500.0, same));
      } else if (n == "Compressor2") {
        PQ_DOC_TRY(add(t, "compressor", m));
        PQ_DOC_TRY(bind(m, "Threshold", c, "Threshold", 0.1, dbOf));
        PQ_DOC_TRY(bind(m, "Ratio", c, "Ratio", 4.0, same));
        PQ_DOC_TRY(bind(m, "Attack", c, "Attack", 2.0, ms));
        PQ_DOC_TRY(bind(m, "Release", c, "Release", 50.0, ms));
        PQ_DOC_TRY(bind(m, "Auto", c, "AutoReleaseControlOnOff", 0.0, same));
        PQ_DOC_TRY(bind(m, "Makeup", c, "Gain", 0.0, same));
        PQ_DOC_TRY(bind(m, "Knee", c, "Knee", 6.0, same));
        PQ_DOC_TRY(bind(m, "Mix", c, "DryWet", 1.0, same));
        PQ_DOC_TRY(bind(m, "Lookahead", c, "LookAhead", 0.0, [&](double x) { return pick(x, {0.0, 0.001, 0.010}); }));
        // Model: Peak, RMS, Expand.
        PQ_DOC_TRY(bind(m, "Detector", c, "Model", 0.0, [](double x) { return x >= 0.5 && x < 1.5 ? 1.0 : 0.0; }));
        PQ_DOC_TRY(bind(m, "Law", c, "Model", 0.0, [](double x) { return x >= 1.5 ? 1.0 : 0.0; }));
      } else if (n == "MultibandDynamics") {
        // Live's numbers are ours but for the times (ms) and the switches: a ratio is its slope in both. A split that is off:
        // the band outside it goes, the middle one takes its range (Live keeps the middle band's settings).
        PQ_DOC_TRY(add(t, "multiband_compressor", m));
        const bool low = d.param("SplitLowMidOn", 1.0) >= 0.5, high = d.param("SplitMidHighOn", 1.0) >= 0.5;
        std::set<std::string> lost;
        std::vector<std::string> silent;
        for (const AlsLoss& l : kMultibandLosses) silent.push_back(l.path);  // (named as what they are)
        silent.push_back("SideChain");
        std::vector<std::string> bands;  // Live's, lowest first
        if (low) bands.push_back("Low");
        else silent.insert(silent.end(), {"SplitLowMid", "GainLow", "InputGainLow", "ActiveLow", "AboveThresholdLow", "AboveRatioLow",
                                          "BelowThresholdLow", "BelowRatioLow", "AttackLow", "ReleaseLow"});
        bands.push_back("Mid");
        if (high) bands.push_back("High");
        else silent.insert(silent.end(), {"SplitMidHigh", "GainHigh", "InputGainHigh", "ActiveHigh", "AboveThresholdHigh", "AboveRatioHigh",
                                          "BelowThresholdHigh", "BelowRatioHigh", "AttackHigh", "ReleaseHigh"});
        if (bands.size() == 1) {  // (ours has two at least)
          bands.push_back("Mid");
          lost.insert("one band for everything (both splits off; two bands with its settings instead)");
        }
        if (bands.size() != 3) {
          EditResult count = setMultibandBands(*sc.snap, ids, m, static_cast<uint32_t>(bands.size()));
          PQ_DOC_TRY(takeAll(count));
        }
        if (low) PQ_DOC_TRY(bind(m, "Crossover 1", c, "SplitLowMid", 120.0, same));
        if (high) PQ_DOC_TRY(bind(m, low ? "Crossover 2" : "Crossover 1", c, "SplitMidHigh", 2500.0, same));
        PQ_DOC_TRY(bind(m, "Amount", c, "GlobalAmount", 1.0, same));
        PQ_DOC_TRY(bind(m, "Time", c, "GlobalTime", 1.0, same));
        PQ_DOC_TRY(bind(m, "Output", c, "OutputGain", 0.0, same));
        PQ_DOC_TRY(bind(m, "Knee", c, "SoftKnee", 1.0, [](double x) { return x >= 0.5 ? 6.0 : 0.0; }));  // ASSUMED: 6 dB
        PQ_DOC_TRY(bind(m, "Detector", c, "EnvelopeIsPeak", 0.0, [](double x) { return x >= 0.5 ? 0.0 : 1.0; }));
        const std::optional<MultibandInfo> made = multibandInfo(*sc.snap, m);
        if (!made || made->bands != bands.size()) return Error{ErrorCode::Unknown, "its bands were not made", {}};
        for (size_t b = 0; b < bands.size(); ++b) {
          const DeviceId g = made->band[b].group;
          const std::string& of = bands[b];
          PQ_DOC_TRY(bind(g, "Input", c, "InputGain" + of, 0.0, same));
          PQ_DOC_TRY(bind(g, "Above Threshold", c, "AboveThreshold" + of, -20.0, same));
          PQ_DOC_TRY(bind(g, "Above Ratio", c, "AboveRatio" + of, 0.0, same));
          PQ_DOC_TRY(bind(g, "Below Threshold", c, "BelowThreshold" + of, -60.0, same));
          PQ_DOC_TRY(bind(g, "Below Ratio", c, "BelowRatio" + of, 0.0, same));
          PQ_DOC_TRY(bind(g, "Attack", c, "Attack" + of, 10.0, ms));
          PQ_DOC_TRY(bind(g, "Release", c, "Release" + of, 200.0, ms));
          PQ_DOC_TRY(bind(g, "Active", c, "Active" + of, 1.0, same));
          // ASSUMED (its manual): a band that is off is passed as it is, its output gain too. Ours keeps the Gain.
          const std::string active = "Active" + of;
          if (d.param(active, 1.0) >= 0.5) PQ_DOC_TRY(bind(g, "Gain", c, "Gain" + of, 0.0, same));
          else silent.push_back("Gain" + of);
          if (d.automation.count(active) != 0 || d.macroMaps.count(active) != 0) lost.insert("a band's Gain going off with it");
          if (d.param("Solo" + of, 0.0) >= 0.5) PQ_DOC_TRY(setUnits(g, "Solo", 1.0));
        }
        namedLosses(d, {}, kMultibandLosses, lost);
        nameLosses(d, "Multiband Compressor", t.track, lost, silent);
      } else if (n == "GlueCompressor") {
        PQ_DOC_TRY(add(t, "compressor", m));
        PQ_DOC_TRY(bind(m, "Threshold", c, "Threshold", 0.0, same));
        PQ_DOC_TRY(bind(m, "Ratio", c, "Ratio", 0.0, [&](double x) { return pick(x, {2.0, 4.0, 10.0}); }));
        PQ_DOC_TRY(bind(m, "Attack", c, "Attack", 0.0, [&](double x) { return pick(x, {0.00001, 0.0001, 0.0003, 0.001, 0.003, 0.01, 0.03}); }));
        const double rel = d.param("Release", 0.0);
        if (rel >= 5.5) PQ_DOC_TRY(setUnits(m, "Auto", 1.0));
        else PQ_DOC_TRY(bind(m, "Release", c, "Release", 0.0, [&](double x) { return pick(x, {0.1, 0.2, 0.4, 0.6, 0.8, 1.2}); }));
        PQ_DOC_TRY(bind(m, "Makeup", c, "Makeup", 0.0, same));
        PQ_DOC_TRY(bind(m, "Mix", c, "DryWet", 1.0, same));
      } else if (n == "Limiter") {
        PQ_DOC_TRY(add(t, "limiter", m));
        PQ_DOC_TRY(bind(m, "Gain", c, "Gain", 0.0, same));
        PQ_DOC_TRY(bind(m, "Ceiling", c, "Ceiling", -0.3, same));
        PQ_DOC_TRY(bind(m, "Release", c, "Release", 300.0, ms));
        PQ_DOC_TRY(bind(m, "Auto", c, "AutoRelease", 1.0, same));
        PQ_DOC_TRY(bind(m, "Lookahead", c, "Lookahead", 1.0, [&](double x) { return pick(x, {0.0015, 0.003, 0.006}); }));
      } else if (n == "Saturator") {
        PQ_DOC_TRY(add(t, "saturator", m));
        PQ_DOC_TRY(bind(m, "Drive", c, "PreDrive", 0.0, same));
        // Live's curves in our order (its own presets name them); the last, the Waveshaper, is not ours.
        if (d.param("Type", 0.0) < 6.5) PQ_DOC_TRY(bind(m, "Type", c, "Type", 0.0, same));
        else rep.notes_.push_back("A Saturator's Waveshaper curve is not ours: Analog Clip in its place");
        PQ_DOC_TRY(bind(m, "Output", c, "PostDrive", 0.0, same));
        PQ_DOC_TRY(bind(m, "Mix", c, "DryWet", 1.0, same));
      } else if (n == "AutoFilter") {
        PQ_DOC_TRY(add(t, "auto_filter", m));
        // Type: lowpass, highpass, bandpass, notch (Morph keeps ours); Slope on: 24 dB (2 stages), off: 12.
        if (d.param("FilterType", 0.0) < 3.5)
          PQ_DOC_TRY(bind(m, "Type", c, "FilterType", 0.0, [&](double x) { return pick(x, {0.0, 1.0, 2.0, 3.0}); }));
        PQ_DOC_TRY(bind(m, "Stages", c, "Slope", 1.0, [](double x) { return x >= 0.5 ? 2.0 : 1.0; }));
        PQ_DOC_TRY(bind(m, "Frequency", c, "Cutoff", 100.0, noteHz));  // Live's cutoff is a pitch (MIDI note)
        PQ_DOC_TRY(bind(m, "Q", c, "Resonance", 0.0, resQ));
        PQ_DOC_TRY(bind(m, "Drive", c, "Drive", 0.0, same));
        PQ_DOC_TRY(bind(m, "Attack", c, "Attack", 6.0, ms));
        PQ_DOC_TRY(bind(m, "Release", c, "Release", 200.0, ms));
        PQ_DOC_TRY(bind(m, "LFO Amount", c, "LfoAmount", 0.0, [](double x) { return x / 100.0; }));
        PQ_DOC_TRY(lfo(m, c));
      } else if (n == "AutoFilter2") {  // Live 12.2's
        const std::string track = findTrackPtr(*sc.snap, t.track)->name;
        const long type = std::lround(d.param("Filter_Type", 0.0));
        if (type > 4) {
          constexpr const char* kOthers[] = {"DJ", "Comb", "Resampling", "Notch + LP", "Vowel"};
          return invalid("its filter type " + std::string(kOthers[std::min(type - 5, 4L)]) + " is not one of ours (" + track + ")");
        }
        PQ_DOC_TRY(add(t, "auto_filter", m));
        std::set<std::string> lost;
        if (type == 4) {  // Morph: low pass, band pass, high pass, notch, low pass
          const double at = std::clamp(d.param("Filter_Morph", 0.0), 0.0, 1.0) * 4.0;
          if (std::abs(at - std::round(at)) > 0.1) lost.insert("a filter between two types (the nearer one)");
          PQ_DOC_TRY(bind(m, "Type", c, "Filter_Morph", 0.0, [&](double x) { return pick(4.0 * x, {0.0, 2.0, 1.0, 3.0, 0.0}); }));
        } else {
          PQ_DOC_TRY(bind(m, "Type", c, "Filter_Type", 0.0, [&](double x) { return pick(x, {0.0, 1.0, 2.0, 3.0}); }));
        }
        PQ_DOC_TRY(bind(m, "Stages", c, "Filter_Slope", 1.0, [](double x) { return x >= 0.5 ? 2.0 : 1.0; }));
        PQ_DOC_TRY(bind(m, "Frequency", c, "Filter_Frequency", 1000.0, same));  // (in Hz now)
        PQ_DOC_TRY(bind(m, "Q", c, "Filter_Resonance", 0.0, resQ));
        // ASSUMED (all of it 0 at rest): the drive's 0 … 1 is our 0 … 24 dB; both amounts, 1 the whole sweep, as ours.
        PQ_DOC_TRY(bind(m, "Drive", c, "Filter_Drive", 0.0, [](double x) { return 24.0 * x; }));
        PQ_DOC_TRY(bind(m, "LFO Amount", c, "Lfo_Amount", 0.0, same));
        PQ_DOC_TRY(bind(m, "Env Amount", c, "Envelope_Amount", 0.0, same));
        PQ_DOC_TRY(bind(m, "Mix", c, "DryWet", 1.0, same));
        const DeviceId env = member(m, "Envelope Follower"), osc = member(m, "LFO");
        PQ_DOC_TRY(bind(env, "Attack", c, "Envelope_Attack", 0.001, same));  // (seconds now)
        PQ_DOC_TRY(bind(env, "Release", c, "Envelope_Release", 0.25, same));
        // Sine, Triangle, Saw, Square, Ramp Up, Ramp Down, Wander, S & H (the order of Live's manual).
        PQ_DOC_TRY(bind(osc, "Shape", c, "Lfo_Waveform", 0.0, [&](double x) { return pick(x, {0.0, 1.0, 2.0, 4.0, 2.0, 3.0, 6.0, 5.0}); }));
        const long time = std::lround(d.param("Lfo_TimeMode", 0.0));  // Hz, seconds, synced, triplet, dotted, sixteenths
        if (time <= 0) PQ_DOC_TRY(bind(osc, "Rate", c, "Lfo_Frequency", 1.0, same));
        else if (time == 1) PQ_DOC_TRY(bind(osc, "Rate", c, "Lfo_Time", 1.0, [](double x) { return 1.0 / std::max(x, 1e-3); }));
        else if (time >= 5) PQ_DOC_TRY(syncedRate(osc, c, "Lfo_Sixteenth", 16.0, [](double x) { return std::max(1.0, std::round(x)) / 4.0; }));
        else {  // (the same 22 rates as ever, the slowest first now)
          const double by = time == 3 ? 2.0 / 3.0 : time == 4 ? 1.5 : 1.0;
          PQ_DOC_TRY(syncedRate(osc, c, "Lfo_SyncedRate", 12.0, [&](double x) { return by * beatRate(21.0 - x); }));
        }
        auto turns = [](double deg) { return deg / 360.0 - std::floor(deg / 360.0); };
        PQ_DOC_TRY(bind(osc, "Phase", c, "Lfo_PhaseOffset", 0.0, turns));
        if (d.param("Lfo_StereoMode", 0.0) < 0.5) PQ_DOC_TRY(bind(osc, "Stereo Phase", c, "Lfo_Phase", 0.0, turns));
        else PQ_DOC_TRY(bind(osc, "Spin", c, "Lfo_Spin", 0.0, same));
        PQ_DOC_TRY(bind(osc, "Smooth", c, "Lfo_Smoothing", 0.0, same));
        namedLosses(d, {}, kAutoFilterLosses, lost);
        auto uses = [&](const char* amount) { return d.param(amount, 0.0) != 0.0 || d.automation.count(amount) != 0 || d.macroMaps.count(amount) != 0; };
        std::vector<std::string> silent;
        for (const AlsLoss& l : kAutoFilterLosses) silent.push_back(l.path);  // (named as what they are)
        if (uses("Lfo_Amount")) namedLosses(d, {}, kAutoFilterLfoLosses, lost);
        else silent.push_back("Lfo_");
        if (uses("Envelope_Amount")) namedLosses(d, {}, kAutoFilterEnvelopeLosses, lost);
        else silent.push_back("Envelope_");
        for (const AlsLoss& l : kAutoFilterLfoLosses) silent.push_back(l.path);
        for (const AlsLoss& l : kAutoFilterEnvelopeLosses) silent.push_back(l.path);
        silent.push_back("SideChain");  // (sidechainOf's)
        nameLosses(d, "Auto Filter", t.track, lost, silent);
      } else if (n == "AutoPan") {
        PQ_DOC_TRY(add(t, "auto_pan", m));
        PQ_DOC_TRY(bind(m, "Amount", c, "Lfo/LfoAmount", 1.0, same));
        PQ_DOC_TRY(bind(m, "Invert", c, "Lfo/LfoInvert", 0.0, same));
        PQ_DOC_TRY(lfo(m, c));
      } else if (n == "Chorus2") {
        PQ_DOC_TRY(add(t, "chorus", m));
        PQ_DOC_TRY(bind(m, "Mode", c, "Mode", 0.0, same));
        PQ_DOC_TRY(bind(m, "Rate", c, "Rate", 1.0, same));
        PQ_DOC_TRY(bind(m, "Amount", c, "Amount", 0.5, same));
        PQ_DOC_TRY(bind(m, "Feedback", c, "Feedback", 0.0, same));
        PQ_DOC_TRY(bind(m, "Invert", c, "InvertFeedback", 0.0, same));
        PQ_DOC_TRY(bind(m, "Width", c, "Width", 1.0, same));
        PQ_DOC_TRY(setUnits(m, "High-pass", d.param("HighpassEnabled", 0.0) >= 0.5 ? d.param("HighpassFrequency", 20.0) : 20.0));
        PQ_DOC_TRY(bind(m, "Warmth", c, "Warmth", 0.0, same));
        PQ_DOC_TRY(bind(m, "Mix", c, "DryWet", 0.5, same));
      } else if (n == "Flanger") {
        PQ_DOC_TRY(add(t, "phaser", m));
        PQ_DOC_TRY(setUnits(m, "Mode", 1.0));
        PQ_DOC_TRY(bind(m, "Time", c, "DelayTime", 2.5, ms));
        PQ_DOC_TRY(bind(m, "Feedback", c, "Feedback", 0.0, same));
        PQ_DOC_TRY(bind(m, "Invert", c, "FeedbackSign", 0.0, same));
        PQ_DOC_TRY(bind(m, "LFO Amount", c, "LfoAmount", 0.5, same));
        PQ_DOC_TRY(bind(m, "Safe Bass", c, "Hipass", 5.0, same));
        PQ_DOC_TRY(bind(m, "Mix", c, "DryWet", 1.0, same));
      } else if (n == "Reverb") {
        PQ_DOC_TRY(add(t, "reverb", m));
        PQ_DOC_TRY(bind(m, "Decay", c, "DecayTime", 2000.0, ms));
        PQ_DOC_TRY(bind(m, "Predelay", c, "PreDelay", 2.5, ms));
      } else if (n == "PhaserNew") {
        // AL.3: Live 12's Phaser-Flanger (names from Live 12's own presets).
        PQ_DOC_TRY(add(t, "phaser", m));
        const double mode = std::clamp(std::round(d.param("Mode", 0.0)), 0.0, 2.0);  // Phaser, Flanger, Doubler: ours
        PQ_DOC_TRY(bind(m, "Mode", c, "Mode", 0.0, [](double x) { return std::clamp(std::round(x), 0.0, 2.0); }));
        PQ_DOC_TRY(bind(m, "Notches", c, "Notches", 4.0, same));
        PQ_DOC_TRY(bind(m, "Center", c, "CenterFrequency", 1000.0, same));
        // Spread 0 … 1 (Live: narrow … wide notches) → our sections' Q 4 … 0.1, even in log (an approximation).
        PQ_DOC_TRY(bind(m, "Spread", c, "Spread", 0.5, [](double x) { return 4.0 * std::pow(0.1 / 4.0, std::clamp(x, 0.0, 1.0)); }));
        if (mode == 1.0) PQ_DOC_TRY(bind(m, "Time", c, "FlangerDelayTime", 0.0025, same));
        if (mode == 2.0) PQ_DOC_TRY(bind(m, "Time", c, "DoublerDelayTime", 0.08, same));
        PQ_DOC_TRY(bind(m, "Feedback", c, "Feedback", 0.0, [](double x) { return std::abs(x); }));
        PQ_DOC_TRY(bind(m, "Invert", c, "Feedback", 0.0, [](double x) { return x < 0.0 ? 1.0 : 0.0; }));
        PQ_DOC_TRY(bind(m, "Warmth", c, "Warmth", 0.0, same));
        PQ_DOC_TRY(bind(m, "Safe Bass", c, "SafeBassFrequency", 5.0, same));
        PQ_DOC_TRY(bind(m, "Mix", c, "DryWet", 1.0, same));
        PQ_DOC_TRY(bind(m, "LFO Amount", c, "Modulation_Amount", 0.5, same));
        if (d.param("Modulation_EnvelopeEnabled", 0.0) >= 0.5) {
          PQ_DOC_TRY(bind(m, "Env Amount", c, "Modulation_EnvelopeAmount", 0.0, same));
          PQ_DOC_TRY(bind(m, "Attack", c, "Modulation_EnvelopeAttack", 0.006, same));
          PQ_DOC_TRY(bind(m, "Release", c, "Modulation_EnvelopeRelease", 0.2, same));
        }
        if (d.param("Modulation_Sync", 0.0) < 0.5) PQ_DOC_TRY(bind(m, "Rate", c, "Modulation_Frequency", 0.2, same));
        PQ_DOC_TRY(bind(m, "Stereo Phase", c, "Modulation_PhaseOffset", 0.0, [](double deg) { return std::fmod(deg, 360.0) / 360.0; }));
      } else if (n == "Delay") {
        // AL.3: Live's Delay → an Audio Effect Rack: a Dry chain and a Wet one (Delay Tap at the left time, Live's filter
        // as a band-pass EQ band after it, the feedback a Utility from the wet end back into the Delay Tap), the
        // chains' volumes Live's dry / wet. Live's L / R times unlinked, ping-pong, modulation and freeze are not ours.
        Target home = t;
        if (!isOn) {
          Result<Target> around = offAround(t, "Delay");
          if (!around) return std::move(around).error();
          home = *around;
        }
        Result<DeviceId> wet = newRack(home, false);
        if (!wet) return std::move(wet).error();
        EditResult dry = addChain(*sc.snap, ids, *wet, 0, "Dry");
        if (!dry) return std::move(dry).error();
        const DeviceId dryChain = dry->devices.front();
        PQ_DOC_TRY(takeAll(dry));
        {
          EditResult rn = renameChain(*sc.snap, *wet, "Wet");
          PQ_DOC_TRY(takeAll(rn));
        }
        const Target w{t.track, *wet, t.midi};
        DeviceId tap;
        PQ_DOC_TRY(add(w, "delay_tap", tap));
        const double bpm = std::clamp(set.tempo, kMinBpm, kMaxBpm);
        if (d.param("DelayLine_SyncL", 1.0) >= 0.5) {
          // Live's synced times: 1, 2, 3, 4, 5, 6, 8, 16 sixteenths (+ an offset we have not); ours a note value list.
          const double beats = pick(d.param("DelayLine_SyncedSixteenthL", 2.0), {1, 2, 3, 4, 5, 6, 8, 16}) / 4.0;
          const std::span<const NoteValue> values = noteValues();
          int32_t at = -1;
          for (size_t i = 0; i < values.size(); ++i)
            if (std::abs(values[i].beats - beats) < 1e-9) at = static_cast<int32_t>(i);
          if (at >= 0) {
            PQ_DOC_TRY(setUnits(tap, "Mode", 1.0));
            PQ_DOC_TRY(setUnits(tap, "Sync", at));
          } else {
            PQ_DOC_TRY(setUnits(tap, "Time", beats * 60.0 / bpm));
          }
        } else {
          PQ_DOC_TRY(bind(tap, "Time", c, "DelayLine_TimeL", 0.375, same));
        }
        DeviceId wetEnd = tap;
        if (d.param("Filter_On", 0.0) >= 0.5) {
          DeviceId band;
          PQ_DOC_TRY(add(w, "eq_band", band));
          PQ_DOC_TRY(take(RenameDevice{band, "Filter"}));
          PQ_DOC_TRY(setUnits(band, "Type", 2.0));  // band pass
          PQ_DOC_TRY(bind(band, "Frequency", c, "Filter_Frequency", 1000.0, same));
          // Bandwidth N octaves → Q = √(2^N) / (2^N − 1).
          PQ_DOC_TRY(bind(band, "Q", c, "Filter_Bandwidth", 8.0, [](double n) {
            const double b = std::exp2(std::max(n, 0.01));
            return std::sqrt(b) / (b - 1.0);
          }));
          wetEnd = band;
        }
        if (d.param("Feedback", 0.0) > 0.0 || d.automation.count("Feedback") != 0 || d.macroMaps.count("Feedback") != 0) {
          EditResult u = pasteBlocks(*sc.snap, ids, t.track, moduleBlocks(ModuleKind::Utility), *wet);
          if (!u) return std::move(u).error();
          const DeviceId fb = u->devices.front();
          PQ_DOC_TRY(takeAll(u));
          PQ_DOC_TRY(take(RenameDevice{fb, "Feedback"}));
          PQ_DOC_TRY(bind(fb, "Gain", c, "Feedback", 0.5, dbOf));
          EditResult a = connectWire(*sc.snap, ids, wetEnd, std::string(kMainPort), fb, std::string(kMainPort));
          PQ_DOC_TRY(takeAll(a));
          EditResult b = connectWire(*sc.snap, ids, fb, std::string(kMainPort), tap, std::string(kMainPort));
          PQ_DOC_TRY(takeAll(b));
        }
        const double mix = std::clamp(d.param("DryWet", 0.5), 0.0, 1.0);
        EditResult dm = setChainMixer(*sc.snap, dryChain, gainDb(1.0 - mix), 0.0f);
        PQ_DOC_TRY(takeAll(dm));
        EditResult wm = setChainMixer(*sc.snap, *wet, gainDb(mix), 0.0f);
        PQ_DOC_TRY(takeAll(wm));
        if (!isOn) PQ_DOC_TRY(take(SetDeviceActive{home.chain, false}));
        ++rep.devices;
        return true;
      } else if (n == "OriginalSimpler" || n == "MultiSampler") {
        if (!t.midi) return false;
        const bool simpler = n == "OriginalSimpler";
        if (d.parts.size() <= 1 || t.chain.valid()) {
          PQ_DOC_TRY(addTo(t, std::string(kModuleItemPrefix) + "sampler", DeviceKind::Instrument, m));
          PQ_DOC_TRY(samplerFrom(m, c, d.parts.empty() ? nullptr : &d.parts.front(), simpler, !t.chain.valid()));
          if (d.parts.size() > 1) rep.notes_.push_back("A Sampler of " + std::to_string(d.parts.size()) + " zones inside a rack: only its first zone");
        } else {
          // Several zones: an Instrument Rack of one Sampler per zone, each chain on its key and velocity zone.
          Result<DeviceId> first = newRack(t, true);
          if (!first) return std::move(first).error();
          for (size_t i = 0; i < d.parts.size(); ++i) {
            const AlsSamplePart& part = d.parts[i];
            Result<DeviceId> chain = rackChain(*first, i);
            if (!chain) return std::move(chain).error();
            if (!part.name.empty()) {
              EditResult rn = renameChain(*sc.snap, *chain, part.name);
              PQ_DOC_TRY(takeAll(rn));
            }
            DeviceId s;
            PQ_DOC_TRY(addTo(Target{t.track, *chain, true}, std::string(kModuleItemPrefix) + "sampler", DeviceKind::Instrument, s));
            PQ_DOC_TRY(samplerFrom(s, Ctx{&d, rack}, &part, false, false));
            PQ_DOC_TRY(zones(*chain, part.keyMin, part.keyMax, part.keyFadeMin, part.keyFadeMax, part.velMin, part.velMax,
                             part.velFadeMin, part.velFadeMax));
            if (!isOn) PQ_DOC_TRY(take(SetDeviceActive{*chain, false}));  // (an instrument switched off passes nothing on)
          }
          ++rep.devices;
          return true;
        }
      } else if (n == "Operator") {
        if (!t.midi) return false;
        PQ_DOC_TRY(addTo(t, std::string(kModuleItemPrefix) + "operator", DeviceKind::Instrument, m));
        PQ_DOC_TRY(operatorFrom(m, c, !t.chain.valid()));
      } else if (n == "InstrumentVector") {  // Live's Wavetable
        if (!t.midi) return false;
        PQ_DOC_TRY(addTo(t, std::string(kModuleItemPrefix) + "wavetable_synth", DeviceKind::Instrument, m));
        PQ_DOC_TRY(wavetableFrom(m, c, !t.chain.valid()));
      } else if (n == "DrumGroupDevice") {
        // A Drum Rack → a Drum Sampler: pad i ← the i-th branch with a note (its key, name, volume / pan, activator,
        // choke group; its Simpler — directly, or inside a rack of one chain — as the pad's Sampler; the devices after
        // it into the pad's chain). More than 16 branches: more pads (copies of the last).
        if (!t.midi || t.chain.valid()) return false;
        PQ_DOC_TRY(addTo(t, std::string(kModuleItemPrefix) + "drum_sampler", DeviceKind::Instrument, m));
        std::optional<DrumKit> kit = drumKitOf(*sc.snap, m);
        if (!kit || kit->pads.empty()) return Error{ErrorCode::Unknown, "the Drum Sampler has no pads", {}};
        const Rack kitRack{kit->rack, &d};
        size_t pad = 0;
        for (const AlsChain& b : d.chains) {
          if (b.key < 0) continue;
          kit = drumKitOf(*sc.snap, m);
          if (pad >= kit->pads.size()) {
            EditResult dup = duplicateChain(*sc.snap, ids, kit->pads.back().chain);
            PQ_DOC_TRY(takeAll(dup));
            kit = drumKitOf(*sc.snap, m);
            if (pad >= kit->pads.size()) return Error{ErrorCode::Unknown, "a pad was not added", {}};
          }
          const DrumPad p0 = kit->pads[pad++];
          EditResult key = setDrumPadKey(*sc.snap, p0.chain, std::clamp(b.key, 0, 127));
          PQ_DOC_TRY(takeAll(key));
          if (b.choke > 0) {
            EditResult ch = setDrumChoke(*sc.snap, p0.chain, static_cast<uint32_t>(std::min<int32_t>(b.choke, kMaxChokeGroup)));
            PQ_DOC_TRY(takeAll(ch));
          }
          PQ_DOC_TRY(chainMixer(p0.chain, b));
          // The pad's instrument: its first device, through racks of one chain.
          std::vector<AlsDevice>& rest = padDevices.emplace_back(b.devices.begin(), b.devices.end());
          size_t taken = 0;  // of them, not for the pad's chain
          bool racksOn = true;
          while (!rest.empty() && rest.front().name == "InstrumentGroupDevice" && rest.front().chains.size() == 1) {
            racksOn = racksOn && rest.front().on;
            std::vector<AlsDevice> inner = rest.front().chains.front().devices;
            inner.insert(inner.end(), rest.begin() + 1, rest.end());
            rest = std::move(inner);
          }
          if (!rest.empty() && (rest.front().name == "OriginalSimpler" || rest.front().name == "MultiSampler")) {
            const AlsDevice& s = rest.front();
            PQ_DOC_TRY(samplerFrom(p0.sampler, Ctx{&s, kitRack}, s.parts.empty() ? nullptr : &s.parts.front(),
                                   s.name == "OriginalSimpler", false));
            if (!s.on || !racksOn) PQ_DOC_TRY(take(SetDeviceActive{p0.sampler, false}));
            ++rep.devices;
            taken = 1;
          } else if (!rest.empty() && rest.front().name != "InstrumentGroupDevice") {
            ++skipped[rest.front().name + " (on a drum pad)"];
            silentWithout(t, rest.front());
            taken = 1;
          }
          PQ_DOC_TRY(placeAll(Target{t.track, p0.chain, true}, std::span<const AlsDevice>(rest).subspan(taken), kitRack));
        }
        if (d.returnChains) rep.notes_.push_back("A Drum Rack's " + count(d.returnChains, "return chain", "return chains") + " not imported");
        PQ_DOC_TRY(finishRack(kitRack));
        if (!isOn) PQ_DOC_TRY(take(SetDeviceActive{m, false}));
        ++rep.devices;
        return true;
      } else if (n == "InstrumentGroupDevice" || n == "AudioEffectGroupDevice") {
        const bool instrument = n == "InstrumentGroupDevice";
        if (instrument && !t.midi) return false;
        if (instrument && t.chain.valid()) {
          // A rack inside an Instrument Rack's chain: its first chain's devices go into that chain (ours nest no
          // instrument rack there), switched off if it is; its macros are not ours.
          if (d.chains.size() > 1)
            rep.notes_.push_back("A nested Instrument Rack: only its first of " + std::to_string(d.chains.size()) + " chains");
          Target in = t;
          in.off = !isOn;
          if (!d.chains.empty()) PQ_DOC_TRY(placeAll(in, d.chains.front().devices, Rack{}));
          return true;
        }
        // Switched off: an Audio Effect Rack of several chains passes its input on once (offAround); one chain does so by
        // itself, and an Instrument Rack's pass nothing on.
        const bool around = !isOn && !instrument && d.chains.size() > 1;
        Target home = t;
        if (around) {
          Result<Target> o = offAround(t, d.userName.empty() ? std::string("Audio Effect Rack") : d.userName);
          if (!o) return std::move(o).error();
          home = *o;
        }
        Result<DeviceId> first = newRack(home, instrument);
        if (!first) return std::move(first).error();
        const Rack r{*first, &d};
        // Chain select zones only when Live's ranges differ between the chains (else every chain plays at 0).
        bool select = false;
        for (const AlsChain& b : d.chains) select = select || b.selMin != 0 || b.selMax != 0;
        std::vector<DeviceId> made;
        for (size_t i = 0; i < d.chains.size(); ++i) {
          const AlsChain& b = d.chains[i];
          Result<DeviceId> chain = rackChain(*first, i);
          if (!chain) return std::move(chain).error();
          made.push_back(*chain);
          PQ_DOC_TRY(placeAll(Target{t.track, *chain, t.midi}, b.devices, r));
          PQ_DOC_TRY(chainMixer(*chain, b));
          if (instrument)
            PQ_DOC_TRY(zones(*chain, b.keyMin, b.keyMax, b.keyFadeMin, b.keyFadeMax, b.velMin, b.velMax, b.velFadeMin, b.velFadeMax));
          if (select) {
            const double lo = std::clamp(b.selMin, 0, 127), hi = std::clamp(b.selMax, b.selMin, 127);
            const Zone z{lo, std::clamp<double>(b.selFadeMin, lo, hi), std::clamp<double>(b.selFadeMax, lo, hi), hi};
            if (zoneValid(z, ZoneKind::Select, KeyZoneUnit::Hz) && !zoneOff(z, ZoneKind::Select, KeyZoneUnit::Hz)) {
              EditResult zr = setChainZone(*sc.snap, ids, *chain, ZoneKind::Select, z);
              PQ_DOC_TRY(takeAll(zr));
            }
          }
        }
        if (select) {
          EditResult sv = setSelectorValue(*sc.snap, *first, std::clamp(std::round(d.param("ChainSelector", 0.0)), 0.0, kSelectMax));
          if (sv) PQ_DOC_TRY(takeAll(sv));
        }
        if (d.returnChains) rep.notes_.push_back("A rack's " + count(d.returnChains, "return chain", "return chains") + " not imported");
        PQ_DOC_TRY(finishRack(r));
        if (around) PQ_DOC_TRY(take(SetDeviceActive{home.chain, false}));
        else if (!isOn)
          for (const DeviceId ch : made) PQ_DOC_TRY(take(SetDeviceActive{ch, false}));
        ++rep.devices;
        return true;
      } else if (n == "PluginDevice") {
        // On a return a plug-in that is not here and was all wet: nothing passes (als_import.h).
        auto silence = [&]() -> Result<bool> {
          if (!isOn || d.pluginInstrument || d.pluginWet.value_or(0.0) < 0.99 ||
              std::find(returns.begin(), returns.end(), t.track) == returns.end())
            return false;
          DeviceId mute;
          PQ_DOC_TRY(add(t, "utility", mute));
          PQ_DOC_TRY(setUnits(mute, "Mute", 1.0));
          const std::string name = d.pluginName.empty() ? std::string("Plug-in") : d.pluginName;
          PQ_DOC_TRY(take(RenameDevice{mute, name + " (missing)"}));
          rep.notes_.push_back(findTrackPtr(*sc.snap, t.track)->name + ": " + name + (d.pluginFormat == "vst2" ? " (a VST2)" : d.pluginFormat == "au" ? " (an Audio Unit)" : "") +
                               " is missing and was 100 % wet; a muted Utility in its place keeps the dry sound out of the return");
          return true;
        };
        if (d.pluginFormat != "vst3" || d.pluginUid.empty()) {
          Result<bool> silent = silence();
          if (silent && *silent) ++rep.devices;
          return silent;
        }
        const bool instrument = d.pluginInstrument;
        if (instrument && !t.midi) return false;
        std::optional<PluginRef> found = opt.findPlugin ? opt.findPlugin("vst3", d.pluginUid) : std::nullopt;
        PluginRef ref;
        if (found) {
          ref = std::move(*found);
        } else {  // a placeholder of that id: the host shows it missing and passes the sound by
          ref.format = "vst3";
          ref.uid = d.pluginUid;
          ref.name = d.pluginName.empty() ? std::string("VST3 ") + d.pluginUid : d.pluginName;
          ref.mainIn = instrument ? 0 : 2;
          ref.mainOut = 2;
          ref.noteIn = instrument ? 1 : 0;
          rep.missingPlugins.push_back(ref.name);
        }
        EditResult a = addPluginDevice(*sc.snap, ids, t.track, std::move(ref), instrument, t.chain.valid() ? kOffPath : kAppend);
        if (!a) return std::move(a).error();
        m = a->devices.empty() ? DeviceId{} : a->devices.front();
        PQ_DOC_TRY(takeAll(a));
        if (t.chain.valid()) {
          EditResult mv = moveIntoChain(*sc.snap, ids, m, kAppend, t.chain);
          PQ_DOC_TRY(takeAll(mv));
        }
        // Not on the tuning in Live: the keys alone (Raw), which are Live's own whatever the tuning (tuningDefOf). On it: ours.
        if (instrument && !d.pluginUsesTuning)
          PQ_DOC_TRY(take(SetDeviceSetting{m, std::string(kPluginPitchOutSetting), static_cast<double>(PluginPitchOut::Raw)}));
        if (!d.processorState.empty())
          rep.pluginStates.emplace_back(m, vst3StateBlob(d.pluginUid, d.processorState, d.controllerState));
        for (const auto& [id, pts] : d.pluginAutomation)
          PQ_DOC_TRY(laneOn(m, pluginParamName(id), pts, [](double v) { return std::clamp(v, 0.0, 1.0); }));
        if (!found)
          if (Result<bool> silent = silence(); !silent) return silent;
        if (d.sidechainTrack >= 0) {
          if (findDevice(*sc.snap, m).device->plugin->sidechainIn > 0) keys.push_back(Key{&d, m, m, "sc", {}});
          else if (found) rep.notes_.push_back(d.pluginName + "'s sidechain was not connected: the plug-in has no such input");
        }
      } else {
        return false;
      }
      if (m.valid() && isGroupDevice(*findDevice(*sc.snap, m).device)) PQ_DOC_TRY(sidechainOf(m, c));
      if (!isOn && m.valid()) PQ_DOC_TRY(take(SetDeviceActive{m, false}));
      ++rep.devices;
      return true;
    };
    for (const auto& [t, id] : made) PQ_DOC_TRY(placeAll(Target{id, {}, t->kind == AlsTrack::Kind::Midi}, t->devices, Rack{}));
    if (p.master) PQ_DOC_TRY(placeAll(Target{p.master->id, {}, false}, set.master.devices, Rack{}));
    // A MIDI track that no instrument of the set took over is silent, as it is in Live without one: never our default synth.
    std::vector<DeviceId> unused;
    for (const DeviceId d : defaults)
      if (findDevice(*sc.snap, d).device != nullptr) unused.push_back(d);
    if (!unused.empty()) {
      EditResult gone = dissolveDevices(*sc.snap, ids, nullptr, unused);
      PQ_DOC_TRY(takeAll(gone));
    }
    // The sidechains, now that every source has its devices (and no track our default synth any more).
    for (const Key& k : keys) {
      const TrackId home = trackOfDevice(k.device);
      const std::string& homeName = findTrackPtr(*sc.snap, home)->name;
      const std::string what = homeName + ": the sidechain of " + (k.live->pluginName.empty() ? k.live->name : k.live->pluginName);
      const auto it = byLiveId.find(k.live->sidechainTrack);
      const Track* from = it != byLiveId.end() ? findTrackPtr(*sc.snap, it->second) : nullptr;
      if (from == nullptr) {
        rep.notes_.push_back(what + " was not connected: its source (" + k.live->sidechainName + ") is not in the set");
        continue;
      }
      const std::vector<CableSource> offered = cableSources(*sc.snap, home, k.input);
      const CableSource* source = nullptr;
      for (const CableSource& s : offered)  // (Pre comes first; a track without devices has it alone)
        if (s.track == from->id && !s.own && (source == nullptr || (s.post && !k.live->sidechainPreFx))) source = &s;
      if (source == nullptr) {
        rep.notes_.push_back(what + " was not connected: " + from->name + " gives it no sound");
        continue;
      }
      const std::string fromName = from->name;
      EditResult wired = setCableSource(*sc.snap, ids, nullptr, k.input, k.param, source->ends, k.on, k.on.valid() ? std::string(kValueParam) : std::string());
      if (const Status s = takeAll(wired); !s) {
        rep.notes_.push_back(what + " was not connected: " + s.error().message);
        continue;
      }
      ++rep.sidechains;
      if (!k.live->sidechainName.empty() && k.live->sidechainName != fromName)
        rep.notes_.push_back(what + " comes from " + fromName + ", the track the set names by its id; its menu text says " + k.live->sidechainName);
    }
    for (const auto& [what, tracks] : without) {
      std::string s;
      for (auto it = tracks.begin(); it != tracks.end(); ++it)  // (a track once, however many of its devices have it)
        if (std::find(tracks.begin(), it, *it) == it) s += (s.empty() ? "" : ", ") + *it;
      rep.notes_.push_back(what + " (" + s + ")");
    }
    for (const auto& [name, n] : skipped) rep.skippedDevices.push_back(n > 1 ? name + " \xC3\x97" + std::to_string(n) : name);
  }
  batchOf(e).commands = std::move(sc.done);
  if (report != nullptr) *report = std::move(rep);
  return e;
}

}  // namespace ops
}  // namespace pq::doc
