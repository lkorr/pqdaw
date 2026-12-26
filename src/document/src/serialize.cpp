// Project file encoding and decoding (T3.5). File format: see serialize.h; the layout written here is the schema
// (version kSchemaVersion). File I/O and the atomic save live in project_io.cpp.

#include "pq/document/serialize.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdint>
#include <cmath>
#include <deque>
#include <iterator>
#include <limits>
#include <optional>
#include <set>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include "checks.h"
#include "pq/document/audio_clip.h"
#include "pq/document/circuit_places.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lanes.h"
#include "pq/document/library_files.h"
#include "pq/document/meta.h"
#include "json_io.h"
#include "pq/meta/data.h"
#include "pq/meta/registry.h"
#include "pq/meta/wavetable.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/modules_eq.h"
#include "pq/document/modules_math.h"

namespace pq::doc {

namespace {

using json::PathSeg;
using json::Reader;
using json::Writer;

// Whether `list` is one thing, as a group preset holds it: a group (first) that is its one top-level block, or (AQ.7) a
// rack's (`item`) chain groups with, beside them, only value blocks (its macros, its selector).
bool oneThing(const std::vector<DevicePtr>& list, std::string_view item) {
  if (list.empty() || !isGroupDevice(*list.front()) || list.front()->group.valid()) return false;
  const bool rack = item == kAudioEffectRack || item == kInstrumentRack;
  for (size_t i = 1; i < list.size(); ++i)
    if (!list[i]->group.valid() && !(rack && (isGroupDevice(*list[i]) || isValueDevice(*list[i])))) return false;
  return true;
}

// ---- Names -------------------------------------------------------------------------------------------------------

constexpr std::array<std::string_view, 5> kTrackKindNames = {"midi", "group", "return", "master", "audio"};
// Indexed by ParamKind (metaParam, trackArm, trackMonitor are never automated: a lane naming one fails the checks).
constexpr std::array<std::string_view, 18> kParamKindNames = {
    "trackVolume", "trackPan",     "trackMute",       "trackSolo",      "trackSend",     "tuningReference",
    "tuningEquave", "mosGenerator", "mosPeriod",       "mosStretch",     "deviceParam",   "wireAmount",
    "metaParam",    "trackArm",     "trackMonitor",    "grooveHardness", "grooveSwing",   "grooveMode"};  // GL.7
static_assert(kParamKindNames.size() == static_cast<size_t>(ParamKind::GrooveMode) + 1);
constexpr std::array<std::string_view, 5> kWireReducerNames = {"sum", "last", "highest", "lowest", "loudest"};
constexpr std::array<std::string_view, 2> kWireLawNames = {"raw", "depth"};  // MD.1 (WireLaw)
// GU.1 (schema 20): a device's "curves" {param: {curve}} (model.h ControlCurve, pq/dsp/curve.h).
constexpr std::array<std::string_view, 6> kCurveShapeNames = {"linear", "exp", "log", "power", "scurve", "joined"};
constexpr std::array<std::string_view, 6> kCurveUnitNames = {"none", "hz", "db", "percent", "seconds", "cents"};
constexpr std::array<std::string_view, 3> kCurveModeNames = {"clip", "wrap", "signed"};
constexpr std::array<std::string_view, 2> kCurveOutputNames = {"none", "dbToGain"};
constexpr std::array<std::string_view, 7> kCurvePresetNames = {"custom", "linear", "octave", "exponential", "logarithmic", "exp0", "vca"};
constexpr std::array<std::string_view, 4> kControlSourceNames = {"cc", "pitchBend", "pressure", "note"};  // VP.9
constexpr std::array<std::string_view, 3> kTakeoverNames = {"pickup", "scale", "none"};
constexpr std::array<std::string_view, 3> kEncodingNames = {"absolute", "twosComplement", "binaryOffset"};  // MM.1
constexpr std::array<std::string_view, 2> kDeviceKindNames = {"instrument", "audioEffect"};
constexpr std::array<std::string_view, 2> kTempoCurveNames = {"step", "linear"};
constexpr std::array<std::string_view, 2> kAnchorNames = {"reference", "note"};
constexpr std::array<std::string_view, 2> kClipModeNames = {"hz", "midi"};  // VP.1: NoteClipMode
constexpr std::array<std::string_view, 3> kGlideShapeNames = {"linear", "s", "bezier"};  // GlideShape::Kind
constexpr std::array<std::string_view, 2> kVibratoUnitNames = {"hz", "beats"};          // NoteVibrato::RateUnit
constexpr std::array<std::string_view, 7> kWarpNames = {"off",     "rePitch", "beats",     "tones",  // T5.3, T6.1
                                                        "texture", "complex", "complexPro"};
// T6.1 (schema 22).
constexpr std::array<std::string_view, 3> kBeatsLoopNames = {"off", "forward", "backForward"};
constexpr std::array<std::string_view, 3> kMonitorNames = {"auto", "in", "off"};
constexpr std::array<std::string_view, 3> kMidiInputNames = {"all", "port", "none"};
constexpr std::array<std::string_view, 2> kNoteInputModeNames = {"keys", "hz"};
constexpr std::array<std::string_view, 4> kKeyMapNames = {"tuning", "consecutive", "twelveTetNearest", "twelveTetHz"};

// T5.3: a 64-bit content hash as 16 lower-case hex digits (JSON integers stop at int64 in many readers).
std::string hashText(uint64_t h) {
  static constexpr char kHex[] = "0123456789abcdef";
  std::string s(16, '0');
  for (int i = 15; i >= 0; --i, h >>= 4) s[static_cast<size_t>(i)] = kHex[h & 15];
  return s;
}
std::optional<uint64_t> parseHashText(std::string_view t) {
  if (t.size() != 16) return std::nullopt;
  uint64_t v = 0;
  for (const char c : t) {
    const int h = (c >= '0' && c <= '9') ? c - '0' : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
    if (h < 0) return std::nullopt;
    v = (v << 4) | static_cast<uint64_t>(h);
  }
  return v;
}

template <size_t N>
int indexOf(const std::array<std::string_view, N>& names, std::string_view v) {
  for (size_t i = 0; i < N; ++i)
    if (names[i] == v) return static_cast<int>(i);
  return -1;
}

template <size_t N>
std::string choices(const std::array<std::string_view, N>& names) {
  std::string out;
  for (size_t i = 0; i < N; ++i) {
    if (i) out += i + 1 == N ? " or " : ", ";
    out += '"';
    out += names[i];
    out += '"';
  }
  return out;
}

std::string colourText(Colour c) {
  static constexpr char kHex[] = "0123456789ABCDEF";
  std::string s = "#";
  for (int shift = 20; shift >= 0; shift -= 4) s += kHex[(c.rgb >> shift) & 0xF];
  return s;
}

std::string ratioText(int64_t n, int64_t d) {
  char buf[48];
  auto r = std::to_chars(buf, buf + sizeof buf, n);
  *r.ptr++ = '/';
  r = std::to_chars(r.ptr, buf + sizeof buf, d);
  return std::string(buf, r.ptr);
}

std::string scalaPitchText(const tuning::ScalaPitch& p) {
  if (p.kind == tuning::ScalaPitch::Kind::Ratio) return ratioText(p.ratio.num(), p.ratio.den());
  return p.largeNum + "/" + p.largeDen;
}

// "n/d": two runs of decimal digits; reduced on read. nullopt if malformed, out of int64, or d == 0.
std::optional<tuning::Rational> parseRatioText(std::string_view t) {
  const size_t slash = t.find('/');
  if (slash == std::string_view::npos || slash == 0 || slash + 1 == t.size()) return std::nullopt;
  int64_t n = 0, d = 0;
  for (char c : t.substr(0, slash))
    if (c < '0' || c > '9') return std::nullopt;
  for (char c : t.substr(slash + 1))
    if (c < '0' || c > '9') return std::nullopt;
  if (std::from_chars(t.data(), t.data() + slash, n).ec != std::errc{}) return std::nullopt;
  if (std::from_chars(t.data() + slash + 1, t.data() + t.size(), d).ec != std::errc{}) return std::nullopt;
  return tuning::Rational::tryMake(n, d);
}

// TW.2a: a scale's "recipe".
constexpr std::array<std::string_view, 6> kJiKinds = {"harmonics", "primodal", "fifths", "fiveLimit", "diamond", "ratios"};
constexpr std::array<std::string_view, 3> kJiFiveLimits = {"major7", "minor7", "chromatic12"};

// ==== Encoder =====================================================================================================

class Encoder {
public:
  explicit Encoder(std::string& out) : out_(out), w_(out) {}

  void project(const Project& p, const ViewState& view) {
    const PathSeg root;
    w_.beginObject(true);
    w_.key("schemaVersion");
    w_.integer(kSchemaVersion);
    timeline(PathSeg(&root, "timeline"), *p.timeline);
    w_.key("loop");
    w_.beginObject(false);
    w_.key("start");
    w_.integer(p.loop.start);
    w_.key("end");
    w_.integer(p.loop.end);
    w_.key("enabled");
    w_.boolean(p.loop.enabled);
    w_.endObject();

    const PathSeg locs(&root, "locators");
    w_.key("locators");
    w_.beginArray(true);
    for (size_t i = 0; i < p.locators->size(); ++i) {
      const Locator& l = (*p.locators)[i];
      const PathSeg at(&locs, i);
      w_.beginObject(false);
      w_.key("id");
      w_.integer(l.id.value);
      w_.key("tick");
      w_.integer(l.tick);
      w_.key("name");
      w_.string(PathSeg(&at, "name"), l.name);
      w_.endObject();
    }
    w_.endArray();

    const PathSeg tuns(&root, "tunings");
    w_.key("tunings");
    w_.beginArray(true);
    for (size_t i = 0; i < p.tunings->size(); ++i) {
      const TuningSlot& s = *(*p.tunings)[i];
      const PathSeg at(&tuns, i);
      w_.beginObject(true);
      w_.key("id");
      w_.integer(s.id.value);
      w_.key("name");
      w_.string(PathSeg(&at, "name"), s.name);
      w_.key("colour");
      w_.string(at, colourText(s.colour));
      w_.key("def");
      tuningDef(PathSeg(&at, "def"), s.def);
      w_.endObject();
    }
    w_.endArray();
    // TU.3: written only when it is not the first tuning (the default's default).
    if (!p.tunings->empty() && p.defaultTuning != p.tunings->front()->id) {
      w_.key("defaultTuning");
      w_.integer(p.defaultTuning.value);
    }
    // GL.5: the grooves (by id; the Master, kMasterGrooveId, last) — written unless they are a new project's (the
    // Master alone, as made: absent = that).
    if (p.grooves && !(p.grooves->size() == 1 && *p.grooves->front() == defaultMasterGroove())) {
      const PathSeg grs(&root, "grooves");
      w_.key("grooves");
      w_.beginArray(true);
      for (size_t i = 0; i < p.grooves->size(); ++i) grooveSlot(PathSeg(&grs, i), *(*p.grooves)[i]);
      w_.endArray();
    }

    trackList(PathSeg(&root, "tracks"), "tracks", p.tracks);
    trackList(PathSeg(&root, "returns"), "returns", p.returns);
    w_.key("master");
    track(PathSeg(&root, "master"), *p.master);
    wires(PathSeg(&root, "wires"), wiresOf(p));
    samples(PathSeg(&root, "samples"), samplesOf(p));
    if (p.punch != PunchRegion{}) {  // T6.1 (schema 22): written only when not the default
      w_.key("punch");
      w_.beginObject(false);
      w_.key("in");
      w_.integer(p.punch.in);
      w_.key("out");
      w_.integer(p.punch.out);
      w_.key("enabled");
      w_.boolean(p.punch.enabled);
      w_.endObject();
    }
    if (p.record != RecordSettings{}) {
      w_.key("record");
      w_.beginObject(false);
      w_.key("countInBars");
      w_.integer(p.record.countInBars);
      w_.key("metronome");
      w_.boolean(p.record.metronome);
      w_.key("metronomeDb");
      w_.number(PathSeg(&root, "record"), p.record.metronomeDb);
      if (p.record.metronomeCue) {  // T6.6 (optional: false when absent)
        w_.key("metronomeCue");
        w_.boolean(true);
      }
      w_.key("overdub");
      w_.boolean(p.record.overdub);
      w_.key("recordQuantize");
      w_.integer(p.record.recordQuantize);
      if (!p.record.automationArm) {  // AR.1 (optional: on when absent)
        w_.key("automationArm");
        w_.boolean(false);
      }
      w_.endObject();
    }
    controlMappings(PathSeg(&root, "controlMappings"), controlMappingsOf(p));  // VP.9
    if (p.mtsEspSource.valid()) {  // VP.11 (absent: the default tuning)
      w_.key("mtsEspSource");
      w_.integer(p.mtsEspSource.value);
    }
    if (p.lockEnvelopes) {  // LK.1 (absent: unlocked)
      w_.key("lockEnvelopes");
      w_.boolean(true);
    }
    if (p.loopOversample != kDefaultLoopOversample) {  // OS.1 (absent: the default)
      w_.key("loopOversample");
      w_.integer(p.loopOversample);
    }
    viewState(p, view);
    w_.endObject();
    out_ += "\n";
  }

  // VP.9: [{port?, channel, source, number, kind, owner, target?, param?, min, max, takeover, encoding?}, …] (absent:
  // none). MM.1: the target any param (kind / owner / target as a lane's; `param` a device param's name; `target` written
  // when not 0 or a send's); `encoding` when not absolute.
  void controlMappings(const PathSeg& at, const ControlMappingList& v) {
    if (v.empty()) return;
    w_.key("controlMappings");
    w_.beginArray(true);
    for (size_t i = 0; i < v.size(); ++i) {
      const ControlMapping& m = v[i];
      const PathSeg el(&at, i);
      w_.beginObject(false);
      if (!m.port.empty()) {
        w_.key("port");
        w_.string(PathSeg(&el, "port"), m.port);
      }
      w_.key("channel");
      w_.integer(m.channel);
      w_.key("source");
      w_.string(el, kControlSourceNames[static_cast<size_t>(m.source)]);
      w_.key("number");
      w_.integer(m.number);
      w_.key("kind");
      w_.string(el, kParamKindNames[static_cast<size_t>(m.target.kind)]);
      w_.key("owner");
      w_.integer(m.target.owner);
      if (m.target.kind == ParamKind::DeviceParam) {
        w_.key("param");
        w_.string(PathSeg(&el, "param"), m.param);
      } else if (m.target.kind == ParamKind::TrackSend || m.target.target != 0) {
        w_.key("target");
        w_.integer(m.target.target);
      }
      w_.key("min");
      w_.number(PathSeg(&el, "min"), m.min);
      w_.key("max");
      w_.number(PathSeg(&el, "max"), m.max);
      w_.key("takeover");
      w_.string(el, kTakeoverNames[static_cast<size_t>(m.takeover)]);
      if (m.encoding != ControlEncoding::Absolute) {
        w_.key("encoding");
        w_.string(el, kEncodingNames[static_cast<size_t>(m.encoding)]);
      }
      w_.endObject();
    }
    w_.endArray();
  }

  // ---- T5.11: user-library files (library_files.h) ----
  void libraryHead(const PathSeg& root, std::string_view format, std::string_view name) {
    library_ = true;
    w_.beginObject(true);
    w_.key("format");
    w_.string(root, format);
    w_.key("schemaVersion");
    w_.integer(kSchemaVersion);
    w_.key("name");
    w_.string(PathSeg(&root, "name"), name);
  }
  void presetFile(const Device& d, std::string_view name, std::span<const uint8_t> pluginState = {}) {
    const std::vector<DevicePtr> one{std::shared_ptr<const Device>(std::shared_ptr<const Device>(), &d)};
    presetFile(one, {}, name, pluginState);
  }
  // GU.2: a group preset holds the group, everything inside it and the wires among them (a block set).
  void presetFile(const std::vector<DevicePtr>& devices, const WireVec& list, std::string_view name,
                  std::span<const uint8_t> pluginState = {}, std::string_view item = {}) {
    const PathSeg root;
    libraryHead(root, "pqpreset", name);
    if (!item.empty()) {  // AQ.7: (in the head: the browser reads what the preset is for from the file's first bytes)
      w_.key("item");
      w_.string(PathSeg(&root, "item"), item);
    }
    const PathSeg devs(&root, "devices");
    w_.key("devices");
    w_.beginArray(true);
    deviceList(devs, devices);
    w_.endArray();
    wires(PathSeg(&root, "wires"), list);
    if (!pluginState.empty()) {  // VP.7: a plugin device's state blob (after the devices: the browser sniffs the head)
      w_.key("pluginState");
      w_.string(PathSeg(&root, "pluginState"), meta::encodeBase64(pluginState));
    }
    w_.endObject();
    out_ += "\n";
  }
  void tuningFile(const TuningFile& f) {
    const PathSeg root;
    libraryHead(root, "pqtuning", f.name);
    w_.key("colour");
    w_.string(root, colourText(f.colour));
    w_.key("def");
    tuningDef(PathSeg(&root, "def"), f.def);
    w_.endObject();
    out_ += "\n";
  }
  void wavetableFile(const WavetableFile& f) {  // WT.7
    const PathSeg root;
    libraryHead(root, "pqwavetable", f.name);
    w_.key("table");
    dataValue(PathSeg(&root, "table"), *f.table);
    w_.endObject();
    out_ += "\n";
  }
  void clipFile(const ClipFile& f) {
    const PathSeg root;
    libraryHead(root, "pqclip", f.name);
    w_.key("clip");
    const PathSeg at(&root, "clip");
    if (f.clip.audio) audioClip(at, *f.clip.audio);
    else clip(at, *f.clip.clip);
    if (f.sample) samples(PathSeg(&root, "samples"), SampleList{*f.sample});
    if (f.tuning) {
      w_.key("tuning");
      tuningDef(PathSeg(&root, "tuning"), *f.tuning);
    }
    w_.endObject();
    out_ += "\n";
  }

private:
  void timeline(const PathSeg& at, const Timeline& t) {
    w_.key("timeline");
    w_.beginObject(true);
    const PathSeg tempo(&at, "tempo");
    w_.key("tempo");
    w_.beginArray(true);
    for (size_t i = 0; i < t.tempo.size(); ++i) {
      const TempoPoint& tp = t.tempo[i];
      const PathSeg pt(&tempo, i);
      w_.beginObject(false);
      w_.key("tick");
      w_.integer(tp.tick);
      w_.key("bpm");
      w_.number(PathSeg(&pt, "bpm"), tp.bpm);
      w_.key("curve");
      w_.string(pt, kTempoCurveNames[static_cast<size_t>(tp.curve)]);
      w_.endObject();
    }
    w_.endArray();
    w_.key("signatures");
    w_.beginArray(true);
    for (const TimeSigChange& c : t.signatures) {
      w_.beginObject(false);
      w_.key("bar");
      w_.integer(c.bar);
      w_.key("numerator");
      w_.integer(c.sig.numerator);
      w_.key("denominator");
      w_.integer(c.sig.denominator);
      w_.endObject();
    }
    w_.endArray();
    w_.endObject();
  }

  // GL.5: {"id", "name", "colour", "enabled", "sections": [{"start", "end", "warpsAutomation"? (written when true),
  // "bar"? / "beat"? (the layers that are on)}]}.
  void grooveSlot(const PathSeg& at, const GrooveSlot& g) {
    w_.beginObject(true);
    w_.key("id");
    w_.integer(g.id.value);
    w_.key("name");
    w_.string(PathSeg(&at, "name"), g.name);
    w_.key("colour");
    w_.string(at, colourText(g.colour));
    w_.key("enabled");
    w_.boolean(g.enabled);
    const PathSeg secs(&at, "sections");
    w_.key("sections");
    w_.beginArray(true);
    for (size_t i = 0; i < g.sections.size(); ++i) {
      const GrooveSection& r = g.sections[i];
      const PathSeg el(&secs, i);
      w_.beginObject(false);
      w_.key("start");
      w_.integer(r.range.start);
      w_.key("end");
      w_.integer(r.range.end);
      if (r.warpsAutomation) {
        w_.key("warpsAutomation");
        w_.boolean(true);
      }
      if (r.groove.bar.period >= 2) {  // GL.1: the layers that are on
        w_.key("bar");
        groove(PathSeg(&el, "bar"), r.groove.bar);
      }
      if (r.groove.beat.period >= 2) {
        w_.key("beat");
        groove(PathSeg(&el, "beat"), r.groove.beat);
      }
      w_.endObject();
    }
    w_.endArray();
    w_.endObject();
  }

  // GR.2 / GM.1: {"period", "divisions", "mos"? {"nL", "nS", "rotation"}, "hardness"?, "swing"?, "offsets"? [ticks],
  // "amount"?} — the optional members written when not their default (no MOS, 0, 0, none, 1).
  void groove(const PathSeg& at, const Groove& g) {
    w_.beginObject(false);
    w_.key("period");
    w_.integer(g.period);
    w_.key("divisions");
    w_.integer(g.divisions);
    if (g.mos.on()) {
      w_.key("mos");
      w_.beginObject(false);
      w_.key("nL");
      w_.integer(g.mos.nL);
      w_.key("nS");
      w_.integer(g.mos.nS);
      w_.key("rotation");
      w_.integer(g.mos.rotation);
      w_.endObject();
    }
    if (g.hardness != 0.0f) {
      w_.key("hardness");
      w_.number(PathSeg(&at, "hardness"), g.hardness);
    }
    if (g.swing != 0.0f) {
      w_.key("swing");
      w_.number(PathSeg(&at, "swing"), g.swing);
    }
    if (!g.offsets.empty()) {
      w_.key("offsets");
      w_.beginArray(false);
      for (const Ticks o : g.offsets) w_.integer(o);
      w_.endArray();
    }
    if (g.amount != 1.0f) {
      w_.key("amount");
      w_.number(PathSeg(&at, "amount"), g.amount);
    }
    w_.endObject();
  }

  void doubles(const PathSeg& at, const std::vector<double>& v) {
    w_.beginArray(false);
    for (size_t i = 0; i < v.size(); ++i) w_.number(PathSeg(&at, i), v[i]);
    w_.endArray();
  }

  void jiRecipe(const PathSeg& at, const tuning::JiRecipe& r) {  // TW.2a
    w_.beginObject(false);
    w_.key("kind");
    w_.string(at, kJiKinds[static_cast<size_t>(r.kind)]);
    w_.key("harmonics");
    w_.beginObject(false);
    w_.key("from");
    w_.integer(r.harmonics.from);
    w_.key("to");
    w_.integer(r.harmonics.to);
    w_.key("under");
    w_.boolean(r.harmonics.under);
    w_.key("repeatAtSpan");
    w_.boolean(r.harmonics.repeatAtSpan);
    w_.endObject();
    w_.key("primodal");
    w_.beginObject(false);
    w_.key("denominator");
    w_.integer(r.primodal.denominator);
    w_.key("notes");
    w_.integer(r.primodal.notes);
    w_.key("primeLimit");
    w_.integer(r.primodal.primeLimit);
    w_.key("pins");
    w_.beginArray(false);
    for (int32_t h : r.primodal.pins) w_.integer(h);
    w_.endArray();
    w_.endObject();
    w_.key("fifths");
    w_.beginObject(false);
    w_.key("notes");
    w_.integer(r.fifths.notes);
    w_.key("below");
    w_.integer(r.fifths.below);
    w_.endObject();
    w_.key("fiveLimit");
    w_.string(at, kJiFiveLimits[static_cast<size_t>(r.fiveLimit)]);
    w_.key("oddLimit");
    w_.integer(r.oddLimit);
    w_.key("ratios");
    w_.beginObject(false);
    w_.key("text");
    w_.string(at, r.ratios.text);
    w_.key("equave");
    w_.string(at, ratioText(r.ratios.equave.num(), r.ratios.equave.den()));
    w_.endObject();
    w_.endObject();
  }

  void tuningDef(const PathSeg& at, const TuningDef& d) {
    w_.beginObject(true);
    if (const tuning::Edo* e = d.edo()) {
      w_.key("kind");
      w_.string(at, "edo");
      w_.key("n");
      w_.integer(e->n());
      if (const auto r = e->equaveRatio()) {
        w_.key("equave");
        w_.string(at, ratioText(r->num(), r->den()));
      } else {
        w_.key("equaveCents");
        w_.number(PathSeg(&at, "equaveCents"), e->equaveCents());
      }
    } else if (const tuning::MosParams* m = d.mos()) {
      w_.key("kind");
      w_.string(at, "mos");
      w_.key("generator");
      w_.number(PathSeg(&at, "generator"), m->generator);
      w_.key("n");
      w_.integer(m->n);
      w_.key("period");
      w_.number(PathSeg(&at, "period"), m->period);
      w_.key("periodsPerEquave");
      w_.integer(m->periodsPerEquave);
      w_.key("rotation");
      w_.integer(m->rotation);
      w_.key("modmos");
      doubles(PathSeg(&at, "modmos"), m->modmos);
      w_.key("genSequence");
      doubles(PathSeg(&at, "genSequence"), m->genSequence);
      w_.key("octaveStretch");
      w_.number(PathSeg(&at, "octaveStretch"), m->octaveStretch);
      if (m->region) {
        const PathSeg rg(&at, "region");
        w_.key("region");
        w_.beginObject(false);
        w_.key("perPeriodSize");
        w_.integer(m->region->perPeriodSize);
        w_.key("lowCents");
        w_.number(PathSeg(&rg, "lowCents"), m->region->lowCents);
        w_.key("highCents");
        w_.number(PathSeg(&rg, "highCents"), m->region->highCents);
        w_.endObject();
      }
    } else {
      const ScaleDef& s = *d.scale();
      w_.key("kind");
      w_.string(at, "scale");
      w_.key("description");
      w_.string(PathSeg(&at, "description"), s.scale.description);
      const PathSeg ps(&at, "pitches");
      w_.key("pitches");
      w_.beginArray(false);
      for (size_t i = 0; i < s.scale.pitches.size(); ++i) {
        const tuning::ScalaPitch& p = s.scale.pitches[i];
        if (p.kind == tuning::ScalaPitch::Kind::Cents)
          w_.number(PathSeg(&ps, i), p.cents);
        else
          w_.string(PathSeg(&ps, i), scalaPitchText(p));
      }
      w_.endArray();
      if (s.mapping) {
        const tuning::KeyboardMapping& k = *s.mapping;
        const PathSeg mp(&at, "mapping");
        w_.key("mapping");
        w_.beginObject(true);
        w_.key("mapSize");
        w_.integer(k.mapSize);
        w_.key("firstKey");
        w_.integer(k.firstKey);
        w_.key("lastKey");
        w_.integer(k.lastKey);
        w_.key("middleKey");
        w_.integer(k.middleKey);
        w_.key("referenceKey");
        w_.integer(k.referenceKey);
        w_.key("referenceHz");
        w_.number(PathSeg(&mp, "referenceHz"), k.referenceHz);
        w_.key("formalOctaveDegree");
        w_.integer(k.formalOctaveDegree);
        w_.key("mapping");
        w_.beginArray(false);
        for (int32_t entry : k.mapping) {
          if (entry == tuning::kUnmappedKey)
            w_.null();
          else
            w_.integer(entry);
        }
        w_.endArray();
        w_.endObject();
      }
      if (s.recipe) {
        w_.key("recipe");
        jiRecipe(PathSeg(&at, "recipe"), *s.recipe);
      }
    }
    w_.key("referenceHz");
    w_.number(PathSeg(&at, "referenceHz"), d.referenceHz);
    w_.endObject();
  }

  void assignment(const PathSeg& at, const TuningAssignment& a) {
    switch (a.mode) {
      case TuningMode::Inherit:
        w_.string(at, "inherit");
        return;
      case TuningMode::Main:
        w_.beginObject(false);
        w_.key("main");
        w_.integer(a.main.value);
        w_.endObject();
        return;
    }
  }

  void trackList(const PathSeg& at, std::string_view key, const std::vector<TrackPtr>& list) {
    w_.key(key);
    w_.beginArray(true);
    for (size_t i = 0; i < list.size(); ++i) track(PathSeg(&at, i), *list[i]);
    w_.endArray();
  }

  void track(const PathSeg& at, const Track& t) {
    w_.beginObject(true);
    w_.key("id");
    w_.integer(t.id.value);
    w_.key("kind");
    w_.string(at, kTrackKindNames[static_cast<size_t>(t.kind)]);
    w_.key("name");
    w_.string(PathSeg(&at, "name"), t.name);
    w_.key("colour");
    w_.string(at, colourText(t.colour));
    w_.key("active");
    w_.boolean(t.active);
    if (t.frozen) {  // FZ.1: written only when set (no schema change)
      w_.key("frozen");
      w_.boolean(true);
    }
    w_.key("tuning");
    assignment(PathSeg(&at, "tuning"), t.tuning);
    if (t.groove.mode != GrooveMode::Inherit) {  // GL.5: written when not Inherit ("off" or {"main": id})
      w_.key("groove");
      if (t.groove.mode == GrooveMode::Off) {
        w_.string(at, "off");
      } else {
        w_.beginObject(false);
        w_.key("main");
        w_.integer(t.groove.main.value);
        w_.endObject();
      }
    }

    const PathSeg mx(&at, "mixer");
    const Mixer& m = t.mixer;
    w_.key("mixer");
    w_.beginObject(false);
    w_.key("volumeDb");
    w_.number(PathSeg(&mx, "volumeDb"), m.volumeDb);
    w_.key("pan");
    w_.number(PathSeg(&mx, "pan"), m.pan);
    if (m.panMode != PanMode::Balance) {  // TX.pan-laws (schema 18): written only when not the default
      w_.key("panMode");
      w_.string(PathSeg(&mx, "panMode"), panModeKey(m.panMode));
    }
    w_.key("mute");
    w_.boolean(m.mute);
    w_.key("solo");
    w_.boolean(m.solo);
    w_.key("arm");
    w_.boolean(m.arm);
    // T6.1 (schema 22): written only when not the default.
    if (m.monitor != MonitorMode::Auto) {
      w_.key("monitor");
      w_.string(mx, kMonitorNames[static_cast<size_t>(m.monitor)]);
    }
    if (!m.audioIn.none()) {
      w_.key("audioIn");
      w_.beginObject(false);
      w_.key("first");
      w_.integer(m.audioIn.firstChannel);
      w_.key("channels");
      w_.integer(m.audioIn.channels);
      w_.endObject();
    }
    if (!(m.midiIn == MidiInput{})) {
      const PathSeg mi(&mx, "midiIn");
      w_.key("midiIn");
      w_.beginObject(false);
      w_.key("kind");
      w_.string(mi, kMidiInputNames[static_cast<size_t>(m.midiIn.kind)]);
      if (m.midiIn.kind == MidiInputKind::Port) {
        w_.key("port");
        w_.string(PathSeg(&mi, "port"), m.midiIn.port);
      }
      w_.key("channel");
      w_.integer(m.midiIn.channel);
      w_.endObject();
    }
    if (m.trackDelayMs != 0.0f) {
      w_.key("trackDelayMs");
      w_.number(PathSeg(&mx, "trackDelayMs"), m.trackDelayMs);
    }
    const PathSeg sends(&mx, "sends");
    w_.key("sends");
    w_.beginArray(false);
    for (size_t i = 0; i < m.sends.size(); ++i) {
      w_.beginObject(false);
      w_.key("target");
      w_.integer(m.sends[i].target.value);
      w_.key("levelDb");
      w_.number(PathSeg(&sends, i), m.sends[i].levelDb);
      w_.key("preFader");
      w_.boolean(m.sends[i].preFader);
      w_.endObject();
    }
    w_.endArray();
    w_.key("output");
    switch (m.output.kind) {
      case OutputKind::Default: w_.string(mx, "default"); break;
      case OutputKind::Master: w_.string(mx, "master"); break;
      case OutputKind::None: w_.string(mx, "none"); break;
      case OutputKind::Track:
        w_.beginObject(false);
        w_.key("track");
        w_.integer(m.output.track.value);
        w_.endObject();
        break;
    }
    w_.endObject();

    const PathSeg lanes(&at, "lanes");
    w_.key("lanes");
    w_.beginArray(true);
    for (size_t i = 0; i < t.lanes.size(); ++i) lane(PathSeg(&lanes, i), *t.lanes[i]);
    w_.endArray();

    const PathSeg devs(&at, "devices");
    w_.key("devices");
    w_.beginArray(true);
    deviceList(devs, t.devices);
    w_.endArray();

    if (t.kind == TrackKind::Midi || t.kind == TrackKind::Audio || !t.clips.empty()) {
      const PathSeg clips(&at, "clips");
      w_.key("clips");
      clipArray(clips, t.clips);
    }
    // T6.1 (schema 22): written only when not the default.
    if (t.noteInput != NoteInput{}) {
      w_.key("noteInput");
      w_.beginObject(false);
      w_.key("mode");
      w_.string(at, kNoteInputModeNames[static_cast<size_t>(t.noteInput.mode)]);
      w_.key("keyMap");
      w_.string(at, kKeyMapNames[static_cast<size_t>(t.noteInput.keyMap)]);
      w_.endObject();
    }
    if (!t.takes.empty()) {
      const PathSeg takes(&at, "takes");
      w_.key("takes");
      w_.beginArray(true);
      for (size_t i = 0; i < t.takes.size(); ++i) {
        const TakeLane& l = *t.takes[i];
        const PathSeg el(&takes, i);
        w_.beginObject(true);
        w_.key("id");
        w_.integer(l.id.value);
        w_.key("name");
        w_.string(PathSeg(&el, "name"), l.name);
        w_.key("clips");
        clipArray(PathSeg(&el, "clips"), l.clips);
        w_.endObject();
      }
      w_.endArray();
    }
    if (t.auditionTake.valid()) {
      w_.key("auditionTake");
      w_.integer(t.auditionTake.value);
    }
    if (t.kind == TrackKind::Group || !t.children.empty()) trackList(PathSeg(&at, "children"), "children", t.children);
    w_.endObject();
  }

  // T5.3: the sample table, one line each (the key only when there are samples).
  void samples(const PathSeg& at, const SampleList& list) {
    if (list.empty()) return;
    w_.key("samples");
    w_.beginArray(true);
    for (size_t i = 0; i < list.size(); ++i) {
      const SampleRef& r = list[i];
      const PathSeg el(&at, i);
      w_.beginObject(false);
      w_.key("id");
      w_.integer(r.id.value);
      w_.key("path");
      w_.string(PathSeg(&el, "path"), r.path);
      w_.key("name");
      w_.string(PathSeg(&el, "name"), r.displayName);
      w_.key("hash");
      w_.string(el, hashText(r.contentHash));
      w_.key("size");
      w_.integer(static_cast<int64_t>(r.size));
      w_.key("frames");
      w_.integer(r.frames);
      w_.key("rate");
      w_.number(PathSeg(&el, "rate"), r.rate);
      w_.key("channels");
      w_.integer(r.channels);
      w_.endObject();
    }
    w_.endArray();
  }

  // T4.7: the modulation wires, one line each (the key only when there are wires); `reducer` only when not "sum".
  template <class List>  // (WireList; WireVec: a block set's)
  void wires(const PathSeg& at, const List& list) {
    if (list.empty()) return;
    w_.key("wires");
    w_.beginArray(true);
    for (size_t i = 0; i < list.size(); ++i) {
      const Wire& wr = list[i];
      const PathSeg el(&at, i);
      w_.beginObject(false);
      w_.key("id");
      w_.integer(wr.id.value);
      if (wr.fromMixerOut()) {  // RT.1 (schema 23): a track's mixer output, instead of a device
        w_.key("mixerOut");
        w_.integer(wr.mixerOut.value);
      } else if (wr.fromNoteSource()) {  // TMM.10-fix2 (schema 12): the note source of a track, instead of a device
        w_.key("notes");
        w_.integer(wr.noteSource.value);
      } else {
        w_.key("from");
        w_.integer(wr.from.value);
      }
      if (!wr.port.empty()) {  // OPT H7 (absent: the main port, "")
        w_.key("port");
        w_.string(PathSeg(&el, "port"), wr.port);
      }
      if (wr.toRecordInput()) {  // RT.1 (schema 23): onto an audio track's Audio In ("param" is "")
        w_.key("audioIn");
        w_.integer(wr.recordInput.value);
      } else if (wr.toMixer()) {  // TX.all-free (schema 17): into a track's mixer ("param" is "")
        w_.key("mixer");
        w_.integer(wr.mixer.value);
      } else {
        w_.key("to");
        w_.integer(wr.to.value);
      }
      if (!wr.param.empty()) {
        w_.key("param");
        w_.string(PathSeg(&el, "param"), wr.param);
      }
      if (wr.depth()) {  // MD.1: a Depth cable says so, with its depth and polarity (a Raw one: neither)
        w_.key("law");
        w_.string(el, kWireLawNames[static_cast<size_t>(wr.law)]);
        w_.key("amount");
        w_.number(PathSeg(&el, "amount"), wr.amount);
        if (wr.bipolar) {
          w_.key("bipolar");
          w_.boolean(true);
        }
      }
      if (wr.reducer != WireReducer::Sum) {
        w_.key("reducer");
        w_.string(el, kWireReducerNames[static_cast<size_t>(wr.reducer)]);
      }
      if (wr.chain) {  // TX.groups-fix1 (schema 15): a grouped series' chain link
        w_.key("chain");
        w_.boolean(true);
      }
      if (wr.normal) {  // MX.5: a jack's normal (model.h Wire::normal)
        w_.key("normal");
        w_.boolean(true);
      }
      if (wr.single) {  // IG.1-2 (schema 19): a single-signal cable (the voices reduced at it)
        w_.key("single");
        w_.boolean(true);
      }
      if (wr.tap) {  // TL.1: where its cable leaves its track's lane (band-local world x; view only)
        w_.key("tap");
        w_.number(PathSeg(&el, "tap"), *wr.tap);
      }
      if (!wr.route.empty()) {  // CB.1: its orthogonal path's offsets, four per stretch (mid, first, rail, last; view only)
        w_.key("route");
        w_.beginArray(false);
        for (const WireRoute& r : wr.route)
          for (const float v : {r.mid, r.first, r.rail, r.last}) w_.number(PathSeg(&el, "route"), v);
        w_.endArray();
      }
      w_.endObject();
    }
    w_.endArray();
  }

  // T4.1: one line per device; params / settings as {name: value} (only those set), `active` only when false.
  // T4.4-fix1 (schema 5): a user device's own patch text as "source": one string per line (diffable; the text is
  // the lines joined by "\n"), the device then written over several lines. The elements of `list` (the caller writes
  // the array's brackets).
  void deviceList(const PathSeg& listAt, const std::vector<DevicePtr>& list) {
    for (size_t i = 0; i < list.size(); ++i) {
      const PathSeg el(&listAt, i);
      deviceHead(el, *list[i]);
      w_.endObject();
    }
  }

  // TMM.3 (schema 10): a meta-module data value (pq/meta/data.h: Floats as {"$f32": base64}). Data trees are shallow
  // (the types define them), so this recursion is bounded by them; the reader caps the depth.
  void dataValue(const PathSeg& at, const meta::DataValue& v) {
    using K = meta::DataValue::Kind;
    switch (v.kind) {
      case K::Null: w_.null(); break;
      case K::Number: w_.number(at, v.number); break;
      case K::String: w_.string(at, v.text); break;
      case K::Floats:
        w_.beginObject(false);
        w_.key("$f32");
        w_.string(at, meta::encodeFloats(v.floats));
        w_.endObject();
        break;
      case K::List:
        w_.beginArray(false);
        for (size_t i = 0; i < v.items.size(); ++i) dataValue(PathSeg(&at, i), v.items[i]);
        w_.endArray();
        break;
      case K::Record:
        w_.beginObject(false);
        for (const auto& [name, value] : v.fields) {
          w_.key(name);
          dataValue(PathSeg(&at, name), value);
        }
        w_.endObject();
        break;
    }
  }

  void metaInstance(const PathSeg& at, const MetaInstance& m) {
    w_.beginObject(false);
    w_.key("type");
    w_.string(PathSeg(&at, "type"), m.type);
    w_.key("version");
    w_.integer(m.version);
    auto values = [&](const char* key, const std::vector<DeviceValue>& v) {
      if (v.empty()) return;
      const PathSeg vat(&at, key);
      w_.key(key);
      w_.beginObject(false);
      for (const DeviceValue& x : v) {
        w_.key(x.name);
        w_.number(PathSeg(&vat, x.name), x.value);
      }
      w_.endObject();
    };
    values("params", m.params);
    values("settings", m.settings);
    if (m.data) {
      w_.key("data");
      dataValue(PathSeg(&at, "data"), *m.data);
    }
    values("laneValues", m.laneValues);  // SL.5 (lanes.h "Lane data")
    if (!m.laneData.empty()) {
      const PathSeg lat(&at, "laneData");
      w_.key("laneData");
      w_.beginObject(false);
      for (const MetaLaneData& x : m.laneData) {
        const std::string lane = std::to_string(x.lane);
        w_.key(lane);
        dataValue(PathSeg(&lat, lane), *x.data);
      }
      w_.endObject();
    }
    w_.endObject();
  }

  void deviceHead(const PathSeg& at, const Device& d) {
    w_.beginObject(d.meta != nullptr || d.panel != nullptr || d.plugin != nullptr);
    w_.key("id");
    w_.integer(d.id.value);
    w_.key("patch");
    w_.string(PathSeg(&at, "patch"), d.patch);
    if (d.kind != DeviceKind::AudioEffect || library_) {  // OPT H7: nearly every block is one
      w_.key("kind");
      w_.string(at, kDeviceKindNames[static_cast<size_t>(d.kind)]);
    }
    if (!d.name.empty()) {  // T4.17 (schema 8): the device's own name
      w_.key("name");
      w_.string(PathSeg(&at, "name"), d.name);
    }
    if (!d.active) {
      w_.key("active");
      w_.boolean(false);
    }
    if (d.group.valid()) {  // TX.groups (schema 14): a member of the group device with this id
      w_.key("group");
      w_.integer(d.group.value);
    }
    auto values = [&](const char* key, const std::vector<DeviceValue>& v) {
      if (v.empty()) return;
      const PathSeg vat(&at, key);
      w_.key(key);
      w_.beginObject(false);
      for (const DeviceValue& x : v) {
        w_.key(x.name);
        w_.number(PathSeg(&vat, x.name), x.value);
      }
      w_.endObject();
    };
    values("params", d.params);
    values("settings", d.settings);
    if (d.defaultPosition) {  // TX.reset-default: a value block's default knob position
      w_.key("default");
      w_.number(PathSeg(&at, "default"), *d.defaultPosition);
    }
    if (!d.curves.empty()) {  // GU.1 (schema 20): the params off their declared curve
      const PathSeg cat(&at, "curves");
      w_.key("curves");
      w_.beginObject(true);
      for (const ControlCurve& c : d.curves) {
        w_.key(c.param);
        curveObject(PathSeg(&cat, c.param), *c.curve);
      }
      w_.endObject();
    }
    if (d.panel) panelObject(PathSeg(&at, "panel"), *d.panel);  // GU.3 (schema 21)
    if (d.plugin) pluginObject(PathSeg(&at, "plugin"), *d.plugin);  // VP.4
    if (d.editorW > 0.0f || d.editorH > 0.0f) {  // PB.5: the node editor's size the user gave it
      const PathSeg eat(&at, "editorSize");
      w_.key("editorSize");
      w_.beginArray(false);
      w_.number(PathSeg(&eat, size_t{0}), d.editorW);
      w_.number(PathSeg(&eat, size_t{1}), d.editorH);
      w_.endArray();
    }
    if (!d.module.empty()) {  // RD.1: a group's definition (the built-in module it was made as)
      w_.key("module");
      w_.string(PathSeg(&at, "module"), d.module);
    }
    if (!d.preset.empty()) {  // PS.1: the preset it was loaded from or saved as
      w_.key("preset");
      w_.string(PathSeg(&at, "preset"), d.preset);
    }
    if (!d.configured.empty()) {  // PB.7: the plugin params the user configured, in order
      w_.key("configured");
      w_.beginArray(false);
      for (const uint32_t id : d.configured) w_.integer(id);
      w_.endArray();
    }
    if (d.meta) {  // TMM.3 (schema 10): one line per instance, by path
      const PathSeg mat(&at, "meta");
      w_.key("meta");
      w_.beginObject(true);
      for (const MetaEntry& e : *d.meta) {
        w_.key(e.path);
        metaInstance(PathSeg(&mat, e.path), e.instance);
      }
      w_.endObject();
    }
  }

  // VP.4 (model.h PluginRef): "plugin": {"format", "uid", "name", "vendor", "version", "path", "io": [main in, main
  // out, sidechain in, note in], "latency", "tail", "state"?, "params": [[id, name, default, steps, flags], …]}.
  void pluginObject(const PathSeg& at, const PluginRef& r) {
    w_.key("plugin");
    w_.beginObject(true);
    auto text = [&](const char* k, const std::string& v) {
      w_.key(k);
      w_.string(PathSeg(&at, k), v);
    };
    text("format", r.format);
    text("uid", r.uid);
    text("name", r.name);
    text("vendor", r.vendor);
    text("version", r.version);
    text("path", r.path);
    w_.key("io");
    w_.beginArray(false);
    for (uint32_t v : {r.mainIn, r.mainOut, r.sidechainIn, r.noteIn}) w_.integer(v);
    w_.endArray();
    w_.key("latency");
    w_.integer(r.latency);
    w_.key("tail");
    w_.integer(r.tail);
    if (r.noteTuning) {  // VP.5
      w_.key("noteTuning");
      w_.boolean(true);
    }
    if (r.noteTuningVerified) {  // VP.13a
      w_.key("noteTuningVerified");
      w_.boolean(true);
    }
    if (!r.state.empty()) text("state", r.state);
    const PathSeg pat(&at, "params");
    w_.key("params");
    w_.beginArray(true);
    for (const PluginParamRef& p : r.params) {
      w_.beginArray(false);
      w_.integer(p.id);
      w_.string(pat, p.name);
      w_.number(pat, p.defaultValue);
      w_.integer(p.steps);
      w_.integer(p.flags);
      w_.endArray();
    }
    w_.endArray();
    w_.endObject();
  }

  // GU.1 (schema 20): {"min", "max", "unit"?, "digits"?, "step"?, "mode"?, "output"?, "preset", "presetArg"?,
  // "points": [[t, y], …], "shapes": [[shape, bend], …], "detents"?: [point index, …] (TX.detent)} (one line).
  // GU.3 (schema 21, pq/document/panel.h): "panel": {"size": [w, h], "elements": [one element per line]}; an element
  // {"id", "kind", "rect": [x, y, w, h], "bind": [{"kind", "device", "name", "meta"}], "style": {name: number | text},
  // "when": {"element", "values"}} — "bind", "style" and "when" only when set, a binding's "meta" only when not "".
  void panelObject(const PathSeg& at, const Panel& p) {
    w_.key("panel");
    w_.beginObject(true);
    w_.key("size");
    w_.beginArray(false);
    w_.number(at, p.width);
    w_.number(at, p.height);
    w_.endArray();
    if (p.fit) {  // SM.9
      w_.key("fit");
      w_.boolean(true);
    }
    const PathSeg eat(&at, "elements");
    w_.key("elements");
    w_.beginArray(true);
    for (size_t i = 0; i < p.elements.size(); ++i) {
      const PanelElement& e = p.elements[i];
      const PathSeg el(&eat, i);
      w_.beginObject(false);
      w_.key("id");
      w_.integer(e.id);
      w_.key("kind");
      w_.string(PathSeg(&el, "kind"), e.kind);
      w_.key("rect");
      w_.beginArray(false);
      for (const float v : {e.x, e.y, e.w, e.h}) w_.number(el, v);
      w_.endArray();
      if (!e.bindings.empty()) {
        const PathSeg bat(&el, "bind");
        w_.key("bind");
        w_.beginArray(false);
        for (const Binding& b : e.bindings) {
          w_.beginObject(false);
          w_.key("kind");
          w_.string(bat, bindingKindName(b.kind));
          if (b.device.valid()) {
            w_.key("device");
            w_.integer(b.device.value);
          }
          if (!b.name.empty()) {
            w_.key("name");
            w_.string(bat, b.name);
          }
          if (!b.meta.empty()) {
            w_.key("meta");
            w_.string(bat, b.meta);
          }
          w_.endObject();
        }
        w_.endArray();
      }
      if (!e.style.empty()) {
        const PathSeg sat(&el, "style");
        w_.key("style");
        w_.beginObject(false);
        for (const StyleField& f : e.style) {
          w_.key(f.name);
          if (f.isText) w_.string(PathSeg(&sat, f.name), f.text);
          else w_.number(PathSeg(&sat, f.name), f.number);
        }
        w_.endObject();
      }
      if (e.when) {
        const PathSeg wat(&el, "when");
        w_.key("when");
        w_.beginObject(false);
        w_.key("element");
        w_.integer(e.when->element);
        w_.key("values");
        w_.beginArray(false);
        for (const double v : e.when->values) w_.number(wat, v);
        w_.endArray();
        if (!e.when->more.empty()) {  // AP.6: further sources
          w_.key("more");
          w_.beginArray(false);
          for (const VisibilityTerm& t : e.when->more) {
            w_.beginObject(false);
            w_.key("element");
            w_.integer(t.element);
            w_.key("values");
            w_.beginArray(false);
            for (const double v : t.values) w_.number(wat, v);
            w_.endArray();
            w_.endObject();
          }
          w_.endArray();
        }
        if (e.when->all) {
          w_.key("all");
          w_.boolean(true);
        }
        w_.endObject();
      }
      w_.endObject();
    }
    w_.endArray();
    w_.endObject();
  }

  void curveObject(const PathSeg& at, const dsp::Curve& c) {
    w_.beginObject(false);
    w_.key("min");
    w_.number(PathSeg(&at, "min"), c.min);
    w_.key("max");
    w_.number(PathSeg(&at, "max"), c.max);
    if (c.unit != dsp::CurveUnit::None) {
      w_.key("unit");
      w_.string(PathSeg(&at, "unit"), kCurveUnitNames[static_cast<size_t>(c.unit)]);
    }
    if (c.digits >= 0) {
      w_.key("digits");
      w_.integer(c.digits);
    }
    if (c.step > 0.0) {
      w_.key("step");
      w_.number(PathSeg(&at, "step"), c.step);
    }
    if (c.mode != dsp::CurveMode::Clip) {
      w_.key("mode");
      w_.string(PathSeg(&at, "mode"), kCurveModeNames[static_cast<size_t>(c.mode)]);
    }
    if (c.output != dsp::CurveOutput::None) {
      w_.key("output");
      w_.string(PathSeg(&at, "output"), kCurveOutputNames[static_cast<size_t>(c.output)]);
    }
    w_.key("preset");
    w_.string(PathSeg(&at, "preset"), kCurvePresetNames[static_cast<size_t>(c.preset)]);
    if (c.presetArg != 0.0) {
      w_.key("presetArg");
      w_.number(PathSeg(&at, "presetArg"), c.presetArg);
    }
    const PathSeg pat(&at, "points");
    w_.key("points");
    w_.beginArray(false);
    for (uint32_t i = 0; i <= c.segments; ++i) {
      w_.beginArray(false);
      w_.number(pat, c.points[i].t);
      w_.number(pat, c.points[i].y);
      w_.endArray();
    }
    w_.endArray();
    const PathSeg sat(&at, "shapes");
    w_.key("shapes");
    w_.beginArray(false);
    for (uint32_t i = 0; i < c.segments; ++i) {
      w_.beginArray(false);
      w_.string(sat, kCurveShapeNames[static_cast<size_t>(c.shapes[i].shape)]);
      w_.number(sat, c.shapes[i].bend);
      w_.endArray();
    }
    w_.endArray();
    bool anyDetent = false;
    for (uint32_t i = 1; i < c.segments; ++i) anyDetent = anyDetent || c.points[i].detent;
    if (anyDetent) {  // TX.detent: the indices of the points that are detents
      w_.key("detents");
      w_.beginArray(false);
      for (uint32_t i = 1; i < c.segments; ++i)
        if (c.points[i].detent) w_.integer(i);
      w_.endArray();
    }
    w_.endObject();
  }


  void lane(const PathSeg& at, const AutomationLane& l) {
    w_.beginObject(true);
    w_.key("id");
    w_.integer(l.id.value);
    w_.key("param");
    w_.beginObject(false);
    w_.key("kind");
    w_.string(at, kParamKindNames[static_cast<size_t>(l.param.kind)]);
    w_.key("owner");
    w_.integer(l.param.owner);
    if (l.param.kind == ParamKind::DeviceParam) {  // T4.18: the param's name (its hash is the target)
      w_.key("name");
      w_.string(at, l.paramName);
    } else if (l.param.kind == ParamKind::TrackSend || l.param.target != 0) {
      w_.key("target");
      w_.integer(l.param.target);
    }
    w_.endObject();
    const PathSeg pts(&at, "points");
    w_.key("points");
    w_.beginArray(true);
    for (size_t i = 0; i < l.points.size(); ++i) {
      const Breakpoint& b = l.points[i];
      const PathSeg pt(&pts, i);
      w_.beginObject(false);
      w_.key("id");
      w_.integer(b.id.value);
      w_.key("tick");
      w_.integer(b.tick);
      w_.key("value");
      w_.number(PathSeg(&pt, "value"), b.value);
      w_.key("curve");
      w_.number(PathSeg(&pt, "curve"), b.curve);
      w_.endObject();
    }
    w_.endArray();
    w_.endObject();
  }

  // A clip list (a track's main lane or a take lane; T6.1: a slot's provenance as the clip's "take").
  void clipArray(const PathSeg& at, const std::vector<ClipSlot>& clips) {
    w_.beginArray(true);
    for (size_t i = 0; i < clips.size(); ++i) {
      if (clips[i].audio) audioClip(PathSeg(&at, i), *clips[i].audio, clips[i].take);  // T5.3
      else clip(PathSeg(&at, i), *clips[i].clip, clips[i].take);
    }
    w_.endArray();
  }

  void clip(const PathSeg& at, const NoteClip& c, LaneId take = {}) {
    w_.beginObject(true);
    w_.key("id");
    w_.integer(c.id.value);
    if (take.valid()) {  // T6.1
      w_.key("take");
      w_.integer(take.value);
    }
    w_.key("name");
    w_.string(PathSeg(&at, "name"), c.name);
    w_.key("colour");
    w_.string(at, colourText(c.colour));
    w_.key("start");
    w_.integer(c.start);
    w_.key("length");
    w_.integer(c.length);
    w_.key("contentStart");
    w_.integer(c.contentStart);
    w_.key("loop");
    w_.beginObject(false);
    w_.key("enabled");
    w_.boolean(c.loop.enabled);
    w_.key("start");
    w_.integer(c.loop.start);
    w_.key("end");
    w_.integer(c.loop.end);
    w_.endObject();
    w_.key("signature");
    w_.beginObject(false);
    w_.key("numerator");
    w_.integer(c.signature.numerator);
    w_.key("denominator");
    w_.integer(c.signature.denominator);
    w_.endObject();
    w_.key("tuning");
    assignment(PathSeg(&at, "tuning"), c.tuning);
    w_.key("active");
    w_.boolean(c.active);
    if (c.mode != NoteClipMode::Hz) {  // VP.1: written only when not the default
      w_.key("mode");
      w_.string(at, kClipModeNames[static_cast<size_t>(c.mode)]);
    }
    if (!c.fundamental.empty()) {  // T3.6-fix1: written only when set, so older files and goldens are unchanged
      const PathSeg fp(&at, "fundamental");
      w_.key("fundamental");
      w_.beginObject(false);
      if (!c.fundamental.steps.empty()) {
        w_.key("steps");
        w_.beginArray(false);
        for (const HarmonicStep& h : c.fundamental.steps) {
          w_.beginObject(false);
          w_.key("note");
          w_.integer(h.note.value);
          w_.key("denominator");
          w_.integer(h.denominator);
          w_.key("ratio");
          w_.string(fp, ratioText(h.ratio.num(), h.ratio.den()));
          w_.endObject();
        }
        w_.endArray();
      }
      w_.endObject();
    }
    const PathSeg notes(&at, "notes");
    w_.key("notes");
    w_.beginArray(true);
    size_t i = 0;
    for (const Note& n : c.notes) note(PathSeg(&notes, i++), n);
    w_.endArray();
    // T7.13: written only when set.
    if (c.groups && !c.groups->empty()) jiGroups(PathSeg(&at, "groups"), *c.groups);
    if (c.written && !c.written->empty()) notesWritten(PathSeg(&at, "written"), *c.written);
    if (c.curves && !c.curves->empty()) noteCurves(PathSeg(&at, "curves"), *c.curves);
    if (c.converted && !c.converted->empty()) notesConverted(PathSeg(&at, "converted"), *c.converted);  // VP.1
    w_.endObject();
  }

  // T5.3: an audio clip, tagged "kind": "audio", one line; the derived Off length too, which the reader re-derives from
  // the tempo map. OPT H7: what is as a new clip has it (contentStartFrame … active) is not written.
  void audioClip(const PathSeg& at, const AudioClip& c, LaneId take = {}) {
    w_.beginObject(false);
    w_.key("kind");
    w_.string(at, "audio");
    w_.key("id");
    w_.integer(c.id.value);
    if (take.valid()) {  // T6.1
      w_.key("take");
      w_.integer(take.value);
    }
    w_.key("name");
    w_.string(PathSeg(&at, "name"), c.name);
    w_.key("colour");
    w_.string(at, colourText(c.colour));
    w_.key("start");
    w_.integer(c.start);
    w_.key("length");
    w_.integer(c.length);
    w_.key("sample");
    w_.integer(c.sample.value);
    w_.key("warp");
    w_.string(at, kWarpNames[static_cast<size_t>(c.warp)]);
    static const AudioClip kNew{};
    // (-0.0 is not the default: it is written, and keeps its sign.)
    const auto number = [&](const char* key, auto v, auto usual) {
      if (v == usual && std::signbit(v) == std::signbit(usual)) return;
      w_.key(key);
      w_.number(PathSeg(&at, key), v);
    };
    number("contentStartFrame", c.contentStartFrame, kNew.contentStartFrame);
    w_.key("seconds");
    w_.number(PathSeg(&at, "seconds"), c.seconds);
    if (c.contentStart != kNew.contentStart) {
      w_.key("contentStart");
      w_.integer(c.contentStart);
    }
    if (c.loop != kNew.loop) {
      w_.key("loop");
      w_.beginObject(false);
      w_.key("enabled");
      w_.boolean(c.loop.enabled);
      w_.key("start");
      w_.integer(c.loop.start);
      w_.key("end");
      w_.integer(c.loop.end);
      w_.endObject();
    }
    number("sourceBpm", c.sourceBpm, kNew.sourceBpm);
    number("gainDb", c.gainDb, kNew.gainDb);
    if (c.transpose.unit != kNew.transpose.unit || c.transpose.steps != kNew.transpose.steps) {
      const PathSeg tp(&at, "transpose");
      w_.key("transpose");
      w_.beginObject(false);
      switch (c.transpose.unit) {
        case TransposeUnit::Cents:
          w_.key("cents");
          w_.number(tp, c.transpose.cents);
          break;
        case TransposeUnit::Steps:
          w_.key("steps");
          w_.integer(c.transpose.steps);
          break;
        case TransposeUnit::Ratio:
          w_.key("ratio");
          w_.string(tp, ratioText(c.transpose.ratio.num(), c.transpose.ratio.den()));
          break;
      }
      w_.endObject();
    }
    number("detuneCents", c.detuneCents, kNew.detuneCents);
    if (c.reverse) {
      w_.key("reverse");
      w_.boolean(true);
    }
    for (const auto& [key, f] : {std::pair<const char*, const AudioFade*>{"fadeIn", &c.fadeIn}, {"fadeOut", &c.fadeOut}}) {
      if (*f == AudioFade{} && !std::signbit(f->curve)) continue;
      w_.key(key);
      w_.beginObject(false);
      w_.key("length");
      w_.integer(f->length);
      w_.key("curve");
      w_.number(PathSeg(&at, key), f->curve);
      w_.endObject();
    }
    if (c.crossfadeIn != kNew.crossfadeIn) {
      w_.key("crossfadeIn");
      w_.integer(c.crossfadeIn);
    }
    if (c.tuning != kNew.tuning) {
      w_.key("tuning");
      assignment(PathSeg(&at, "tuning"), c.tuning);
    }
    if (!c.active) {
      w_.key("active");
      w_.boolean(false);
    }
    if (c.noEdgeFade) {  // FZ.x-fix: written only when set (no schema change)
      w_.key("noEdgeFade");
      w_.boolean(true);
    }
    if (c.playedTime) {  // BR22.M, BR25.C: likewise
      w_.key("heldGroove");
      w_.boolean(true);
    }
    if (!c.markers.empty()) {  // T6.1 (schema 22): [[sourceFrame, contentTick], …]
      const PathSeg ms(&at, "markers");
      w_.key("markers");
      w_.beginArray(false);
      for (size_t i = 0; i < c.markers.size(); ++i) {
        w_.beginArray(false);
        w_.number(PathSeg(&ms, i), c.markers[i].sourceFrame);
        w_.integer(c.markers[i].content);
        w_.endArray();
      }
      w_.endArray();
    }
    if (c.warpParams != WarpParams{}) {
      const PathSeg wp(&at, "warpParams");
      const WarpParams& w = c.warpParams;
      w_.key("warpParams");
      w_.beginObject(false);
      w_.key("granulation");
      w_.integer(w.beatsGranulation);
      w_.key("beatsLoop");
      w_.string(wp, kBeatsLoopNames[static_cast<size_t>(w.beatsLoop)]);
      w_.key("beatsEnvelope");
      w_.number(wp, w.beatsEnvelope);
      w_.key("grainSizeMs");
      w_.number(wp, w.grainSizeMs);
      w_.key("flux");
      w_.number(wp, w.flux);
      w_.key("formants");
      w_.number(wp, w.formants);
      w_.key("envelope");
      w_.number(wp, w.envelope);
      w_.endObject();
    }
    w_.endObject();
  }

  // One line per note; fields at their default (release 64, chance 1, range 0, enabled) are omitted.
  void note(const PathSeg& at, const Note& n) {
    w_.beginObject(false);
    w_.key("id");
    w_.integer(n.id.value);
    w_.key("start");
    w_.integer(n.start);
    w_.key("length");
    w_.integer(n.length);
    w_.key("pitch");
    pitch(at, n.pitch);
    w_.key("velocity");
    w_.number(PathSeg(&at, "velocity"), n.velocity);
    if (n.releaseVelocity != 64.0f || std::signbit(n.releaseVelocity)) {
      w_.key("releaseVelocity");
      w_.number(PathSeg(&at, "releaseVelocity"), n.releaseVelocity);
    }
    if (n.chance != 1.0f) {
      w_.key("chance");
      w_.number(PathSeg(&at, "chance"), n.chance);
    }
    if (n.velocityRange != 0.0f || std::signbit(n.velocityRange)) {
      w_.key("velocityRange");
      w_.number(PathSeg(&at, "velocityRange"), n.velocityRange);
    }
    if (n.flags & kNoteDisabled) {
      w_.key("disabled");
      w_.boolean(true);
    }
    if (n.flags & ~static_cast<uint32_t>(kNoteDisabled)) json::fail(at, "unknown note flags");
    w_.endObject();
  }

  // A pitch identity (a note's, a written identity).
  void pitch(const PathSeg& at, const tuning::PitchId& p) {
    w_.beginObject(false);
    switch (p.kind()) {
      case tuning::PitchKind::Degree:
        w_.key("degree");
        w_.integer(p.degree());
        w_.key("equave");
        w_.integer(p.equave());
        break;
      case tuning::PitchKind::Ratio:
        w_.key("ratio");
        w_.string(at, ratioText(p.rawNum(), p.rawDen()));
        if (p.anchorKind() != tuning::AnchorKind::Reference) {
          w_.key("anchor");
          w_.string(at, kAnchorNames[static_cast<size_t>(p.anchorKind())]);
        }
        if (p.anchorId() != 0) {
          w_.key("anchorId");
          w_.integer(p.anchorId());
        }
        break;
      case tuning::PitchKind::Cents:
        w_.key("cents");
        w_.number(PathSeg(&at, "pitch"), p.cents());
        break;
      case tuning::PitchKind::Key:  // VP.1: {"key": k, "offset": cents}, offset only when set
        w_.key("key");
        w_.integer(p.key());
        if (p.keyOffsetCents() != 0.0f || std::signbit(p.keyOffsetCents())) {
          w_.key("offset");
          w_.number(PathSeg(&at, "offset"), p.keyOffsetCents());
        }
        break;
    }
    w_.endObject();
  }

  // ---- T7.13: JI groups, written identities and note curves (written only when the clip has any) ----
  void curvePoints(const PathSeg& at, const std::vector<Breakpoint>& pts) {
    w_.beginArray(false);
    for (const Breakpoint& b : pts) {
      w_.beginObject(false);
      w_.key("tick");
      w_.integer(b.tick);
      w_.key("value");
      w_.number(at, b.value);
      if (b.curve != 0.0f || std::signbit(b.curve)) {
        w_.key("curve");
        w_.number(at, b.curve);
      }
      w_.endObject();
    }
    w_.endArray();
  }
  void glideShape(const PathSeg& at, const GlideShape& shape) {
    w_.key("shape");
    w_.string(at, kGlideShapeNames[static_cast<size_t>(shape.kind)]);
    if (!(shape == GlideShape{shape.kind})) {
      w_.key("handles");
      w_.beginArray(false);
      for (const float h : {shape.x1, shape.y1, shape.x2, shape.y2}) w_.number(at, h);
      w_.endArray();
    }
  }
  void jiGroups(const PathSeg& at, const JiGroupList& list) {
    w_.key("groups");
    w_.beginArray(true);
    for (size_t i = 0; i < list.size(); ++i) {
      const JiGroup& g = list[i];
      const PathSeg el(&at, i);
      w_.beginObject(false);
      w_.key("id");
      w_.integer(g.id.value);
      w_.key("anchor");
      w_.integer(g.anchor.value);
      w_.key("index");
      w_.integer(g.index);
      if (!g.tuned) {  // T7.16a: Back to Tuning (the reading and the warps are kept)
        w_.key("tuned");
        w_.boolean(false);
      }
      if (!g.warps.empty()) {
        w_.key("warps");
        w_.beginArray(false);
        for (const JiWarp& w : g.warps) {
          w_.beginObject(false);
          w_.key("at");
          w_.integer(w.at);
          w_.key("glide");
          w_.integer(w.glide);
          glideShape(el, w.shape);
          w_.key("toJi");
          w_.boolean(w.toJi);
          w_.endObject();
        }
        w_.endArray();
      }
      w_.endObject();
    }
    w_.endArray();
  }
  void notesConverted(const PathSeg& at, const NoteConvertedList& list) {
    w_.key("converted");
    w_.beginArray(true);
    for (size_t i = 0; i < list.size(); ++i) {
      w_.beginObject(false);
      w_.key("note");
      w_.integer(list[i].note.value);
      w_.key("original");
      pitch(PathSeg(&at, i), list[i].original);
      w_.key("key");
      pitch(PathSeg(&at, i), list[i].asKey);
      w_.endObject();
    }
    w_.endArray();
  }
  void notesWritten(const PathSeg& at, const NoteWrittenList& list) {
    w_.key("written");
    w_.beginArray(true);
    for (size_t i = 0; i < list.size(); ++i) {
      w_.beginObject(false);
      w_.key("note");
      w_.integer(list[i].note.value);
      w_.key("pitch");
      pitch(PathSeg(&at, i), list[i].written);
      w_.endObject();
    }
    w_.endArray();
  }
  void noteCurves(const PathSeg& at, const NoteCurveList& list) {
    w_.key("curves");
    w_.beginArray(true);
    for (size_t i = 0; i < list.size(); ++i) {
      w_.beginObject(false);
      w_.key("note");
      w_.integer(list[i].note.value);
      if (!list[i].pitch.empty()) {
        w_.key("pitch");
        curvePoints(PathSeg(&at, i), list[i].pitch);
      }
      if (list[i].bendIn.set()) noteBend(PathSeg(&at, i), "in", list[i].bendIn);    // T7.11a
      if (list[i].bendOut.set()) noteBend(PathSeg(&at, i), "out", list[i].bendOut);
      if (list[i].vibrato.set()) noteVibrato(PathSeg(&at, i), list[i].vibrato);  // T7.14
      if (!list[i].pressure.empty()) {  // VP.10b
        w_.key("pressure");
        curvePoints(PathSeg(&at, i), list[i].pressure);
      }
      if (!list[i].timbre.empty()) {
        w_.key("timbre");
        curvePoints(PathSeg(&at, i), list[i].timbre);
      }
      w_.endObject();
    }
    w_.endArray();
  }
  void noteVibrato(const PathSeg& at, const NoteVibrato& v) {
    w_.key("vibrato");
    w_.beginObject(false);
    w_.key("depth");
    w_.number(at, v.depthCents);
    w_.key("rate");
    w_.number(at, v.rate);
    w_.key("unit");
    w_.string(at, kVibratoUnitNames[static_cast<size_t>(v.unit)]);
    w_.key("onset");
    w_.integer(v.onset);
    w_.key("fadeIn");
    w_.integer(v.fadeIn);
    w_.key("end");
    w_.integer(v.end);
    w_.key("fadeOut");
    w_.integer(v.fadeOut);
    w_.endObject();
  }
  void noteBend(const PathSeg& at, std::string_view key, const NoteBend& b) {
    w_.key(key);
    w_.beginObject(false);
    w_.key("other");
    w_.integer(b.other.value);
    w_.key("length");
    w_.integer(b.length);
    glideShape(at, b.shape);
    w_.endObject();
  }

  void viewState(const Project& p, const ViewState& v) {
    std::vector<uint32_t> trackIds, laneIds;
    forEachTrack(p, [&](const Track& t, const Track*) {
      trackIds.push_back(t.id.value);
      for (const LanePtr& l : t.lanes) laneIds.push_back(l->id.value);
    });
    std::sort(trackIds.begin(), trackIds.end());
    std::sort(laneIds.begin(), laneIds.end());
    auto live = [](const std::vector<uint32_t>& ids, uint32_t id) { return std::binary_search(ids.begin(), ids.end(), id); };

    std::vector<std::pair<uint32_t, TrackView>> tv;
    for (const auto& [id, view] : v.tracks)
      if (live(trackIds, id.value)) tv.emplace_back(id.value, view);
    std::vector<std::pair<uint32_t, LaneView>> lv;
    for (const auto& [id, view] : v.lanes)
      if (live(laneIds, id.value)) lv.emplace_back(id.value, view);
    std::sort(tv.begin(), tv.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    std::sort(lv.begin(), lv.end(), [](const auto& a, const auto& b) { return a.first < b.first; });

    w_.key("view");
    w_.beginObject(true);
    w_.key("tracks");
    w_.beginArray(true);
    for (const auto& [id, view] : tv) {
      w_.beginObject(false);
      w_.key("id");
      w_.integer(id);
      w_.key("folded");
      w_.boolean(view.folded);
      w_.key("height");
      w_.integer(view.height);
      w_.endObject();
    }
    w_.endArray();
    w_.key("lanes");
    w_.beginArray(true);
    for (const auto& [id, view] : lv) {
      w_.beginObject(false);
      w_.key("id");
      w_.integer(id);
      w_.key("visible");
      w_.boolean(view.visible);
      w_.key("height");
      w_.integer(view.height);
      w_.endObject();
    }
    w_.endArray();
    // T4.13: the project patch view's nudges, only when there are any (files without them are unchanged).
    std::vector<uint32_t> entityIds = trackIds;
    forEachTrack(p, [&](const Track& t, const Track*) {
      for (const DevicePtr& d : t.devices) entityIds.push_back(d->id.value);
    });
    std::sort(entityIds.begin(), entityIds.end());
    std::vector<std::pair<uint32_t, PatchNudge>> nv;
    for (const auto& [id, n] : v.patchNudges)
      if (live(entityIds, id) && !n.empty()) nv.emplace_back(id, n);
    std::sort(nv.begin(), nv.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (!nv.empty()) {
      w_.key("patch");
      w_.beginArray(true);
      const PathSeg at(nullptr, "patch");
      for (const auto& [id, n] : nv) {
        w_.beginObject(false);
        w_.key("id");
        w_.integer(id);
        w_.key("dx");
        w_.number(at, n.dx);
        w_.key("dy");
        w_.number(at, n.dy);
        if (n.scale != 1.0f) {  // TX.resize: a block's scale, only when not 1 (older files and readers unchanged)
          w_.key("scale");
          w_.number(at, n.scale);
        }
        // TX.orbit-ports: a pinned main port's angle on the block's outline, in whole hundredths of a degree.
        if (n.inPinned) {
          w_.key("pinIn");
          w_.number(at, patchPinDegrees(n.inAngle));
        }
        if (n.outPinned) {
          w_.key("pinOut");
          w_.number(at, patchPinDegrees(n.outAngle));
        }
        if (n.mixerPlaced) {  // TX.mixer-look: a track's mixer where the user placed it (from its band's corner)
          w_.key("mixerX");
          w_.number(at, n.mixerX);
          w_.key("mixerY");
          w_.number(at, n.mixerY);
        }
        if (n.laneH != 0.0f) {  // TL.1: a band's lane height (world units; 0 = the default)
          w_.key("laneH");
          w_.number(at, n.laneH);
        }
        if (n.folded) {  // TL.1: a band's circuit collapsed (its lane stays)
          w_.key("folded");
          w_.boolean(true);
        }
        if (n.tuningOpen) {  // BR.tuning-block: a MIDI band's tuning block opened to its wheel
          w_.key("tuningOpen");
          w_.boolean(true);
        }
        if (n.tuningWheel) {  // BR.tuning-outside: … grown to the full wheel
          w_.key("tuningWheel");
          w_.boolean(true);
        }
        if (n.grooveOpen) {  // GL.2: a band's groove block opened to its circle
          w_.key("grooveOpen");
          w_.boolean(true);
        }
        if (n.placeIn != 0) {  // BR.H: dx / dy are the block's place in this group
          w_.key("in");
          w_.integer(n.placeIn);
          if (n.byHand) {  // IS.8c
            w_.key("byHand");
            w_.boolean(true);
          }
        }
        if (n.pinTop != 0.0f) {  // BR.H: a group's slot as its blocks got their places
          w_.key("slot");
          w_.beginArray(false);
          w_.number(at, n.pinTop);
          w_.number(at, n.slotW);
          w_.number(at, n.slotH);
          w_.endArray();
        }
        w_.endObject();
      }
      w_.endArray();
    }
    // GU.5: the groups' panel windows, only when there are any (files without them are unchanged).
    std::vector<std::pair<uint32_t, PanelWindowView>> pw;
    std::vector<uint32_t> deviceIds;  // SW.B1: exactly what the reader accepts (no track ids)
    forEachTrack(p, [&](const Track& t, const Track*) {
      for (const DevicePtr& d : t.devices) deviceIds.push_back(d->id.value);
    });
    std::sort(deviceIds.begin(), deviceIds.end());
    for (const auto& [id, win] : v.panelWindows)
      if (live(deviceIds, id) && !win.empty()) pw.emplace_back(id, win);
    std::sort(pw.begin(), pw.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (!pw.empty()) {
      w_.key("panels");
      w_.beginArray(true);
      const PathSeg at(nullptr, "panels");
      for (const auto& [id, win] : pw) {
        w_.beginObject(false);
        w_.key("id");
        w_.integer(id);
        w_.key("open");
        w_.boolean(win.open);
        if (win.minimised) {
          w_.key("minimised");
          w_.boolean(true);
        }
        if (win.edit) {
          w_.key("edit");
          w_.boolean(true);
        }
        w_.key("x");
        w_.number(at, win.x);
        w_.key("y");
        w_.number(at, win.y);
        w_.key("w");
        w_.number(at, win.w);
        w_.key("h");
        w_.number(at, win.h);
        if (!win.folds.empty()) {  // SM.9
          w_.key("folds");
          w_.beginArray(false);
          for (const auto& [fid, o] : win.folds) {
            w_.beginArray(false);
            w_.integer(fid);
            w_.integer(o ? 1 : 0);
            w_.endArray();
          }
          w_.endArray();
        }
        w_.endObject();
      }
      w_.endArray();
    }
    // VP.6: the plugin editors' modes and window places, only when there are any.
    std::vector<std::pair<uint32_t, PluginEditorView>> ed;
    for (const auto& [id, e] : v.pluginEditors)
      if (live(entityIds, id) && !e.empty()) ed.emplace_back(id, e);
    std::sort(ed.begin(), ed.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (!ed.empty()) {
      w_.key("editors");
      w_.beginArray(true);
      for (const auto& [id, e] : ed) {
        w_.beginObject(false);
        w_.key("id");
        w_.integer(id);
        w_.key("mode");
        w_.string(PathSeg(nullptr, "editors"),
                  e.mode == PluginEditorMode::Window ? "window" : e.mode == PluginEditorMode::Node ? "node" : "off");
        if (e.placed) {
          w_.key("x");
          w_.integer(e.x);
          w_.key("y");
          w_.integer(e.y);
        }
        w_.endObject();
      }
      w_.endArray();
    }
    circuitPlaces(p, v);
    w_.endObject();
  }

  // IS.7: what stands where in the circuit view's layouts (serialize.h "circuit"), only what holds and only when there is any.
  void circuitPlaces(const Project& p, const ViewState& v) {
    if (!p.circuitPlaces && !v.circuitHomes) return;
    const PlaceIndex index(p);
    bool any = false;
    const auto begin = [&] {
      if (std::exchange(any, true)) return;
      w_.key("circuit");
      w_.beginObject(true);
    };
    for (size_t l = 0; l < kCircuitLayouts; ++l) {
      const LayoutPlaces* moved = p.circuitPlaces ? &p.circuitPlaces->layouts[l] : nullptr;
      const LayoutPlaces* homes = v.circuitHomes ? &v.circuitHomes->layouts[l] : nullptr;
      const uint32_t shuffles = moved != nullptr ? moved->shuffles : 0;
      if (homes != nullptr && homes->shuffles != shuffles) homes = nullptr;
      std::array<std::vector<const CircuitPlace*>, kPlaceParts> parts[2];
      const auto take = [&](const LayoutPlaces* from, bool home) {
        bool some = false;
        if (from != nullptr)
          for (const CircuitPlace& c : from->places)
            if (index.parentOf(c.key) == c.parent && c.round == (home && moved != nullptr ? moved->resetsOf(c.parent) : 0)) {
              parts[home][static_cast<size_t>(c.key.part)].push_back(&c);
              some = true;
            }
        return some;
      };
      const bool some[2] = {take(moved, false), take(homes, true)};
      if (!some[0] && !some[1] && shuffles == 0) continue;
      begin();
      w_.key(kCircuitLayoutNames[l]);
      w_.beginObject(true);
      if (shuffles != 0) {
        w_.key("shuffles");
        w_.integer(shuffles);
      }
      if (some[1] && homes->arrangement != 0) {
        w_.key("arrangement");
        w_.integer(homes->arrangement);
      }
      for (size_t s = 0; s < 2; ++s) {
        if (!some[s]) continue;
        w_.key(kPlaceSetNames[s]);
        w_.beginObject(true);
        for (size_t k = 0; k < kPlaceParts; ++k) {
          if (parts[s][k].empty()) continue;
          w_.key(kPlacePartNames[k]);
          w_.beginArray(false);
          for (const CircuitPlace* c : parts[s][k]) {
            w_.beginArray(false);
            w_.integer(c->key.id);
            w_.integer(static_cast<int64_t>(c->x));
            w_.integer(static_cast<int64_t>(c->y));
            if (c->band != 0) w_.integer(c->band);
            w_.endArray();
          }
          w_.endArray();
        }
        w_.endObject();
      }
      w_.endObject();
    }
    if (any) w_.endObject();
  }

  std::string& out_;
  Writer w_;
  bool library_ = false;  // a library file: its blocks say their kind (the browser sorts by it: library/index.h sniffDeviceCategory)
};

// ==== Decoder =====================================================================================================

constexpr std::string_view kUnknownKey = "unknown key";  // (the repair below tells it by this)

// Iterates the members of an object whose allowed keys are `names`: unknown and duplicate keys are errors.
class Members {
public:
  Members(Reader& r, const PathSeg& at, std::span<const std::string_view> names) : r_(r), at_(at), names_(names) {
    r_.beginObject(at_);
    start_ = r_.valueStart();
  }
  // Index of the next key in `names`, or −1 at the end of the object. T5.x-perf-audio: the name after the previous
  // match is tried first (files list most keys in `names` order), then all of them.
  int next() {
    std::string_view k;
    if (!r_.nextKey(at_, k)) return -1;
    if (hint_ < names_.size() && names_[hint_] == k) return take(hint_);
    for (size_t i = 0; i < names_.size(); ++i)
      if (names_[i] == k) return take(i);
    const std::string key(k);
    r_.failHere(PathSeg(&at_, key), std::string(kUnknownKey), ErrorCode::InvalidArgument);
  }
  bool has(int i) const noexcept { return (seen_ & (uint64_t{1} << i)) != 0; }
  int take(size_t i) {
    if (seen_ & (uint64_t{1} << i)) r_.failHere(PathSeg(&at_, names_[i]), "duplicate key");
    seen_ |= uint64_t{1} << i;
    hint_ = i + 1;
    return static_cast<int>(i);
  }
  // Errors for the first of `required` that did not appear.
  void require(std::initializer_list<int> required) const {
    for (int i : required)
      if (!has(i))
        json::fail(at_, "missing key \"" + std::string(names_[static_cast<size_t>(i)]) + "\"",
                   ErrorCode::InvalidArgument, start_);
  }
  size_t start() const noexcept { return start_; }

private:
  Reader& r_;
  const PathSeg& at_;
  std::span<const std::string_view> names_;
  uint64_t seen_ = 0;
  size_t start_ = 0;
  size_t hint_ = 0;
};

constexpr uint32_t kMaxId = 0xFFFFFFFEu;  // so IdSource::reserveThrough(maxEntityId) never wraps to 0

class Decoder {
public:
  explicit Decoder(std::string_view text) : r_(text) {}

  LoadedProject project() {
    const PathSeg root;
    static constexpr std::string_view K[] = {"schemaVersion", "timeline", "loop",   "locators", "tunings",
                                             "tracks",        "returns",  "master", "view",     "wires",
                                             "samples",       "punch",    "record", "defaultTuning",
                                             "controlMappings", "mtsEspSource", "grooves", "lockEnvelopes",
                                             "loopOversample"};
    enum { kVer, kTimeline, kLoop, kLocators, kTunings, kTracks, kReturns, kMaster, kView, kWires, kSamples, kPunch,
           kRecord, kDefaultTuning, kControlMappings, kMtsEspSource, kGrooves, kLockEnvelopes, kLoopOversample };
    auto np = std::make_shared<Project>();
    LoadedProject out;
    Members m(r_, root, K);
    ControlMappingList mappings;
    RawView rawView;
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg at(&root, K[static_cast<size_t>(k)]);
      switch (k) {
        case kVer: {
          const int64_t v = r_.readInt(at);
          if (v != kSchemaVersion) r_.failValue(at, "unexpected schema version " + std::to_string(v));
          break;
        }
        case kTimeline: np->timeline = timeline(at); break;
        case kLoop: np->loop = loop(at); break;
        case kLocators: np->locators = locators(at); break;
        case kTunings: np->tunings = tunings(at); break;
        case kTracks: np->tracks = trackArray(at, TrackList::Main, 1); break;
        case kReturns: np->returns = trackArray(at, TrackList::Returns, 1); break;
        case kMaster: np->master = track(at, TrackList::Master, 1); break;
        case kView: rawView = view(at); break;
        case kWires: np->wires = wireList(at); break;
        case kSamples: np->samples = sampleList(at); break;
        case kPunch: np->punch = punch(at); break;      // T6.1
        case kRecord: np->record = record(at); break;  // T6.1
        case kDefaultTuning: np->defaultTuning = TuningId{ref(at)}; break;  // TU.3
        case kControlMappings: mappings = controlMappingList(at); break;  // VP.9
        case kMtsEspSource: np->mtsEspSource = TrackId{ref(at)}; break;   // VP.11
        case kGrooves: np->grooves = grooveSlots(at); break;  // GL.5
        case kLockEnvelopes: np->lockEnvelopes = r_.readBool(at); break;  // LK.1
        case kLoopOversample: {  // OS.1
          const int64_t v = r_.readInt(at);
          if (v < 0 || v > 16 || !validLoopOversample(static_cast<uint32_t>(v)))
            r_.failValue(at, "loopOversample is 1, 2, 4, 8 or 16 (found " + std::to_string(v) + ")");
          np->loopOversample = static_cast<uint8_t>(v);
          break;
        }
      }
    }
    m.require({kVer, kTimeline, kLoop, kLocators, kTunings, kTracks, kReturns, kMaster});
    r_.expectEnd(root);
    // TU.3: absent = the first tuning.
    if (!m.has(kDefaultTuning)) np->defaultTuning = np->tunings->front()->id;
    else if (!findTuning(*np, np->defaultTuning)) json::fail(PathSeg(&root, "defaultTuning"), "no tuning with this id");
    // GL.5: no grooves: a new project's (the default Master). Else the Master must be among them.
    np->masterGroove = kMasterGrooveId;
    if (!m.has(kGrooves))
      np->grooves = std::make_shared<const GrooveList>(GrooveList{std::make_shared<const GrooveSlot>(defaultMasterGroove())});
    else if (!findGroove(*np, kMasterGrooveId))
      json::fail(PathSeg(&root, "grooves"), "the Master groove (id " + std::to_string(kMasterGrooveId.value) + ") is missing");
    // T5.3: warp-Off lengths are derived from the tempo map (whatever the file says).
    for (std::vector<TrackPtr>* list : {&np->tracks, &np->returns})
      for (TrackPtr& t : *list) t = syncedTrack(*np->timeline, t);

    validate(root, *np);
    const PathSeg cmAt(&root, "controlMappings");
    std::set<ParamRef> mapped;
    for (size_t i = 0; i < mappings.size(); ++i) {  // VP.9: against the whole project (the target's device)
      const PathSeg el(&cmAt, i);
      check(el, detail::checkControlMapping(*np, mappings[i]));
      if (!mapped.insert(mappings[i].target).second) json::fail(el, "two mappings of one param");
    }
    std::sort(mappings.begin(), mappings.end(), [](const ControlMapping& a, const ControlMapping& b) { return a.target < b.target; });
    if (!mappings.empty()) np->controlMappings = std::make_shared<const ControlMappingList>(std::move(mappings));
    out.project = np;
    out.view = resolveView(PathSeg(&root, "view"), rawView, *np);
    resolveCircuit(PathSeg(&root, "view"), rawView, *np, out.view);
    return out;
  }

  // ---- T5.11: user-library files (library_files.h). Keys 0, 1, 2 are "format", "schemaVersion", "name". ----
  void libraryKey(int k, const PathSeg& f, std::string_view format, std::string& name) {
    if (k == 0) {
      if (str(f) != format) r_.failValue(f, "format must be \"" + std::string(format) + "\"");
    } else if (k == 1) {
      const int64_t v = r_.readInt(f);
      if (v > kSchemaVersion)
        r_.failValue(f, "the file was saved by a newer pqdaw (schema " + std::to_string(v) + "; this build reads up to " +
                            std::to_string(kSchemaVersion) + ")", ErrorCode::Unsupported);
      // GU.1 / AU.2: before 20 a preset stored values, not knob positions (no conversion: no compatibility).
      if (v < 20) r_.failValue(f, "library files start at schema 20", ErrorCode::Unsupported);
    } else {
      name = str(f);
    }
  }
  void finishLibrary(const PathSeg& root) {
    r_.expectEnd(root);
    std::sort(ids_.begin(), ids_.end());
    if (std::adjacent_find(ids_.begin(), ids_.end()) != ids_.end())
      json::fail(root, "id " + std::to_string(*std::adjacent_find(ids_.begin(), ids_.end())) + " is used twice");
  }
  PresetFile presetFile() {
    const PathSeg root;
    static constexpr std::string_view K[] = {"format", "schemaVersion", "name", "devices", "wires", "pluginState", "item"};
    PresetFile out;
    Members m(r_, root, K);
    size_t devicesPos = 0;
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&root, K[static_cast<size_t>(k)]);
      if (k < 3) {
        libraryKey(k, f, "pqpreset", out.name);
        continue;
      }
      if (k == 4) {  // GU.2: a group preset's wires
        if (std::shared_ptr<const WireList> w = wireList(f)) out.blocks.wires = w->vec();
        continue;
      }
      if (k == 5) {  // VP.7: a plugin device's state
        if (!meta::decodeBase64(str(f), out.pluginState)) r_.failValue(f, "not base64");
        continue;
      }
      if (k == 6) {  // AQ.7: what it is a preset of
        out.item = str(f);
        continue;
      }
      devicesPos = r_.valueStart();
      out.blocks.devices = devices(f);
    }
    m.require({0, 1, 2, 3});
    finishLibrary(root);
    {
      const PathSeg devs(&root, "devices");
      std::vector<DevicePtr>& list = out.blocks.devices;
      // One device, or (GU.2) a GROUP PRESET: one top-level group (first) with everything inside it, and their wires.
      const bool group = list.size() > 1 || !out.blocks.wires.empty();
      if (list.empty() || (group && !oneThing(list, out.item)))
        json::fail(devs, "a preset holds one device, or a group (first) with what is inside it", ErrorCode::InvalidArgument,
                   devicesPos);
      if (group) {
        check(devs, detail::checkList(detail::ListKind::MidiTrack, list));
        for (const DevicePtr& d : list)  // GU.3: a panel binds what is inside its group
          if (d->panel)
            if (std::string why = bindingsProblem(list, d->id, *d->panel); !why.empty()) json::fail(devs, why);
        std::unordered_set<uint32_t> inside;
        for (const DevicePtr& d : list) inside.insert(d->id.value);
        for (const Wire& w : out.blocks.wires)
          if (w.fromNoteSource() || w.toMixer() || inside.count(w.from.value) == 0 || inside.count(w.to.value) == 0)
            json::fail(PathSeg(&root, "wires"), "wire " + std::to_string(w.id.value) + " leaves the preset's blocks");
      }
      out.device = list.front();
    }
    return out;
  }
  TuningFile tuningFile() {
    const PathSeg root;
    static constexpr std::string_view K[] = {"format", "schemaVersion", "name", "colour", "def"};
    TuningFile out;
    Members m(r_, root, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&root, K[static_cast<size_t>(k)]);
      if (k < 3) libraryKey(k, f, "pqtuning", out.name);
      if (k == 3) out.colour = colour(f);
      if (k == 4) out.def = tuningDef(f);
    }
    m.require({0, 1, 2, 3, 4});
    finishLibrary(root);
    return out;
  }
  WavetableFile wavetableFile() {  // WT.7
    const PathSeg root;
    static constexpr std::string_view K[] = {"format", "schemaVersion", "name", "table"};
    WavetableFile out;
    Members m(r_, root, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&root, K[static_cast<size_t>(k)]);
      if (k < 3) libraryKey(k, f, "pqwavetable", out.name);
      if (k == 3) {
        out.table = std::make_shared<const meta::DataValue>(dataValue(f, 0));
        if (std::string p = meta::wavetableDataProblem(*out.table); !p.empty()) r_.failValue(f, p);
      }
    }
    m.require({0, 1, 2, 3});
    finishLibrary(root);
    return out;
  }
  ClipFile clipFile() {
    const PathSeg root;
    static constexpr std::string_view K[] = {"format", "schemaVersion", "name", "clip", "samples", "tuning"};
    ClipFile out;
    std::shared_ptr<const SampleList> table;
    Members m(r_, root, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&root, K[static_cast<size_t>(k)]);
      if (k < 3) libraryKey(k, f, "pqclip", out.name);
      if (k == 3) out.clip = clip(f);
      if (k == 4) table = sampleList(f);
      if (k == 5) out.tuning = tuningDef(f);  // TU.3
    }
    m.require({0, 1, 2, 3});
    const PathSeg clipAt(&root, "clip");
    if (out.clip.audio) {
      if (!table || table->size() != 1 || table->front().id != out.clip.audio->sample)
        json::fail(PathSeg(&root, "samples"), "an audio clip carries exactly its own sample");
      out.sample = table->front();
    } else if (table) {
      json::fail(PathSeg(&root, "samples"), "only audio clips carry a sample");
    }
    // The clip file has no project tunings (its tuning's definition is the file's "tuning").
    const TuningAssignment& ta = out.clip.audio ? out.clip.audio->tuning : out.clip.clip->tuning;
    if (ta.mode != TuningMode::Inherit) json::fail(PathSeg(&clipAt, "tuning"), "a clip file has no project tunings");
    finishLibrary(root);
    return out;
  }

private:
  // ---- Scalars ----
  uint32_t defineId(const PathSeg& at) {
    const uint32_t id = ref(at);
    ids_.push_back(id);
    return id;
  }
  uint32_t ref(const PathSeg& at) {
    const int64_t v = r_.readInt(at);
    if (v < 1 || v > kMaxId) r_.failValue(at, "id must be in [1, 4294967294]");
    return static_cast<uint32_t>(v);
  }
  uint32_t u32(const PathSeg& at) {
    const int64_t v = r_.readInt(at);
    if (v < 0 || v > std::numeric_limits<uint32_t>::max()) r_.failValue(at, "must be in [0, 4294967295]");
    return static_cast<uint32_t>(v);
  }
  int32_t i32(const PathSeg& at) {
    const int64_t v = r_.readInt(at);
    if (v < std::numeric_limits<int32_t>::min() || v > std::numeric_limits<int32_t>::max())
      r_.failValue(at, "must be a 32-bit integer");
    return static_cast<int32_t>(v);
  }
  Ticks tick(const PathSeg& at) {
    const Ticks t = r_.readInt(at);
    check(at, detail::checkTick(t, "tick"));
    return t;
  }
  Ticks length(const PathSeg& at) {
    const Ticks t = r_.readInt(at);
    check(at, detail::checkLength(t, "length"));
    return t;
  }
  std::string str(const PathSeg& at) {
    std::string s;
    r_.readString(at, s);
    return s;
  }
  Colour colour(const PathSeg& at) {
    std::string s;
    r_.readString(at, s);
    uint32_t v = 0;
    bool ok = s.size() == 7 && s[0] == '#';
    for (size_t i = 1; ok && i < 7; ++i) {
      const char c = s[i];
      const int h = (c >= '0' && c <= '9') ? c - '0' : (c >= 'A' && c <= 'F') ? c - 'A' + 10
                                                       : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1;
      if (h < 0) ok = false;
      v = (v << 4) | static_cast<uint32_t>(h < 0 ? 0 : h);
    }
    if (!ok) r_.failValue(at, "colour must be \"#RRGGBB\"");
    return Colour{v};
  }
  template <size_t N>
  int name(const PathSeg& at, const std::array<std::string_view, N>& names, const char* what) {
    std::string s;
    r_.readString(at, s);
    const int i = indexOf(names, s);
    if (i < 0) r_.failValue(at, std::string(what) + " must be " + choices(names));
    return i;
  }
  // Turns a failed model check into an error at `at` (the last value read).
  void check(const PathSeg& at, const Status& s) {
    if (!s) r_.failValue(at, s.error().message);
  }
  void checkAt(const PathSeg& at, size_t pos, const Status& s) {
    if (!s) json::fail(at, s.error().message, ErrorCode::InvalidArgument, pos);
  }

  // ---- Timeline ----
  std::shared_ptr<const Timeline> timeline(const PathSeg& at) {
    static constexpr std::string_view K[] = {"tempo", "signatures"};
    auto t = std::make_shared<Timeline>();
    t->tempo.clear();
    t->signatures.clear();
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg list(&at, K[static_cast<size_t>(k)]);
      r_.beginArray(list);
      const size_t listStart = r_.valueStart();
      for (size_t i = 0; r_.nextElement(list); ++i) {
        const PathSeg el(&list, i);
        if (k == 0) {
          static constexpr std::string_view P[] = {"tick", "bpm", "curve"};
          TempoPoint tp;
          Members pm(r_, el, P);
          for (int q; (q = pm.next()) >= 0;) {
            const PathSeg f(&el, P[static_cast<size_t>(q)]);
            if (q == 0) tp.tick = tick(f);
            if (q == 1) tp.bpm = r_.readDouble(f);
            if (q == 2) tp.curve = static_cast<TempoCurve>(name(f, kTempoCurveNames, "curve"));
          }
          pm.require({0, 1, 2});
          t->tempo.push_back(tp);
        } else {
          static constexpr std::string_view P[] = {"bar", "numerator", "denominator"};
          TimeSigChange c;
          Members pm(r_, el, P);
          for (int q; (q = pm.next()) >= 0;) {
            const PathSeg f(&el, P[static_cast<size_t>(q)]);
            if (q == 0) c.bar = r_.readInt(f);
            if (q == 1) c.sig.numerator = i32(f);
            if (q == 2) c.sig.denominator = i32(f);
          }
          pm.require({0, 1, 2});
          t->signatures.push_back(c);
        }
      }
      if (k == 0) {
        Result<TempoMap> map = TempoMap::create(t->tempo);
        checkAt(list, listStart, map ? Status(Ok{}) : Status(map.error()));
        t->tempoMap = std::move(map).value();
      } else {
        Result<TimeSigMap> map = TimeSigMap::create(t->signatures);
        checkAt(list, listStart, map ? Status(Ok{}) : Status(map.error()));
        t->sigMap = std::move(map).value();
      }
    }
    m.require({0, 1});
    return t;
  }

  // GR.2 / GM.1: a groove (writer's groove()); refused unless normalised (what the commands store).
  Groove groove(const PathSeg& at) {
    static constexpr std::string_view K[] = {"period", "divisions", "mos", "hardness", "swing", "offsets", "amount"};
    Groove g;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 0) g.period = r_.readInt(f);
      if (k == 1) g.divisions = static_cast<int32_t>(std::clamp<int64_t>(r_.readInt(f), INT32_MIN, INT32_MAX));
      if (k == 2) {
        static constexpr std::string_view N[] = {"nL", "nS", "rotation"};
        Members nm(r_, f, N);
        for (int q; (q = nm.next()) >= 0;) {
          const PathSeg h(&f, N[static_cast<size_t>(q)]);
          const auto v = static_cast<int32_t>(std::clamp<int64_t>(r_.readInt(h), INT32_MIN, INT32_MAX));
          if (q == 0) g.mos.nL = v;
          if (q == 1) g.mos.nS = v;
          if (q == 2) g.mos.rotation = v;
        }
        nm.require({0, 1});
      }
      if (k == 3) g.hardness = r_.readFloat(f);
      if (k == 4) g.swing = r_.readFloat(f);
      if (k == 5) {
        r_.beginArray(f);
        for (size_t i = 0; r_.nextElement(f); ++i) g.offsets.push_back(r_.readInt(PathSeg(&f, i)));
      }
      if (k == 6) g.amount = r_.readFloat(f);
    }
    m.require({0, 1});
    checkAt(at, m.start(), grooveIsNormal(g) ? Status(Ok{}) : Status(detail::invalid("groove is not normalised")));
    return g;
  }

  LoopRegion loop(const PathSeg& at) {
    static constexpr std::string_view K[] = {"start", "end", "enabled"};
    LoopRegion l;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 0) l.start = tick(f);
      if (k == 1) l.end = tick(f);
      if (k == 2) l.enabled = r_.readBool(f);
    }
    m.require({0, 1, 2});
    if (l.end <= l.start) json::fail(at, "loop end must be after loop start", ErrorCode::InvalidArgument, m.start());
    return l;
  }

  std::shared_ptr<const LocatorList> locators(const PathSeg& at) {
    auto list = std::make_shared<LocatorList>();
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      static constexpr std::string_view K[] = {"id", "tick", "name"};
      Locator l;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) l.id = LocatorId{defineId(f)};
        if (k == 1) l.tick = tick(f);
        if (k == 2) l.name = str(f);
      }
      m.require({0, 1, 2});
      if (!list->empty() && std::pair(list->back().tick, list->back().id) >= std::pair(l.tick, l.id))
        json::fail(el, "locators must be sorted by (tick, id)", ErrorCode::InvalidArgument, m.start());
      list->push_back(std::move(l));
    }
    return list;
  }

  // ---- Tunings ----
  // GL.5: the named grooves (writer's grooveSlot); each checked (checkGrooveSlot), sorted by id.
  std::shared_ptr<const GrooveList> grooveSlots(const PathSeg& at) {
    auto list = std::make_shared<GrooveList>();
    r_.beginArray(at);
    const size_t start = r_.valueStart();
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      static constexpr std::string_view K[] = {"id", "name", "colour", "enabled", "sections"};
      GrooveSlot g;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) g.id = GrooveId{defineId(f)};
        if (k == 1) g.name = str(f);
        if (k == 2) g.colour = colour(f);
        if (k == 3) g.enabled = r_.readBool(f);
        if (k == 4) {
          r_.beginArray(f);
          for (size_t j = 0; r_.nextElement(f); ++j) {
            const PathSeg se(&f, j);
            static constexpr std::string_view P[] = {"start", "end", "warpsAutomation", "bar", "beat"};
            GrooveSection sec;
            Members pm(r_, se, P);
            for (int q; (q = pm.next()) >= 0;) {
              const PathSeg pf(&se, P[static_cast<size_t>(q)]);
              if (q == 0) sec.range.start = tick(pf);
              if (q == 1) sec.range.end = tick(pf);
              if (q == 2) sec.warpsAutomation = r_.readBool(pf);
              if (q == 3) sec.groove.bar = groove(pf);  // GL.1: the layers (an absent one is off)
              if (q == 4) sec.groove.beat = groove(pf);
            }
            pm.require({0, 1});
            g.sections.push_back(std::move(sec));
          }
        }
      }
      m.require({0, 1, 2, 3, 4});
      std::sort(g.sections.begin(), g.sections.end(), [](const GrooveSection& x, const GrooveSection& y) { return x.range.start < y.range.start; });
      check(el, detail::checkGrooveSlot(g));
      list->push_back(std::make_shared<const GrooveSlot>(std::move(g)));
    }
    if (list->empty()) json::fail(at, "a project needs its Master groove", ErrorCode::InvalidArgument, start);
    std::sort(list->begin(), list->end(), [](const GrooveSlotPtr& x, const GrooveSlotPtr& y) { return x->id < y->id; });
    return list;
  }

  std::shared_ptr<const TuningList> tunings(const PathSeg& at) {
    auto list = std::make_shared<TuningList>();
    r_.beginArray(at);
    const size_t start = r_.valueStart();
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      static constexpr std::string_view K[] = {"id", "name", "colour", "def"};
      TuningSlot s;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) s.id = TuningId{defineId(f)};
        if (k == 1) s.name = str(f);
        if (k == 2) s.colour = colour(f);
        if (k == 3) s.def = tuningDef(f);
      }
      m.require({0, 1, 2, 3});
      list->push_back(std::make_shared<const TuningSlot>(std::move(s)));
    }
    if (list->empty()) json::fail(at, "a project needs at least one main tuning", ErrorCode::InvalidArgument, start);
    return list;
  }

  std::vector<double> doubleArray(const PathSeg& at) {
    std::vector<double> v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) v.push_back(r_.readDouble(PathSeg(&at, i)));
    return v;
  }

  TuningDef tuningDef(const PathSeg& at) {
    static constexpr std::string_view K[] = {"kind",          "referenceHz", "n",           "equave",
                                             "equaveCents",   "generator",   "period",      "periodsPerEquave",
                                             "rotation",      "modmos",      "genSequence", "octaveStretch",
                                             "region",        "description", "pitches",     "mapping",
                                             "recipe"};
    enum {
      kKind, kRef, kN, kEquave, kEquaveCents, kGen, kPeriod, kPpe, kRot, kModmos, kGenSeq, kStretch, kRegion,
      kDesc, kPitches, kMapping, kRecipe, kCount
    };
    constexpr std::array<std::string_view, 3> kKinds = {"edo", "mos", "scale"};
    int kind = -1;
    TuningDef d;
    int64_t n = 0;
    std::optional<tuning::Rational> equave;
    double equaveCents = 0.0;
    tuning::MosParams mos;
    ScaleDef scale;
    std::array<size_t, kCount> pos{};
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case kKind: kind = name(f, kKinds, "kind"); break;
        case kRef: d.referenceHz = r_.readDouble(f); break;
        case kN: n = r_.readInt(f); break;
        case kEquave: {
          const std::string s = str(f);
          equave = parseRatioText(s);
          if (!equave) r_.failValue(f, "equave must be a ratio \"n/d\" of positive integers");
          break;
        }
        case kEquaveCents: equaveCents = r_.readDouble(f); break;
        case kGen: mos.generator = r_.readDouble(f); break;
        case kPeriod: mos.period = r_.readDouble(f); break;
        case kPpe: mos.periodsPerEquave = i32(f); break;
        case kRot: mos.rotation = i32(f); break;
        case kModmos: mos.modmos = doubleArray(f); break;
        case kGenSeq: mos.genSequence = doubleArray(f); break;
        case kStretch: mos.octaveStretch = r_.readDouble(f); break;
        case kRegion: mos.region = region(f); break;
        case kDesc: scale.scale.description = str(f); break;
        case kPitches: scale.scale.pitches = scalaPitches(f); break;
        case kMapping: scale.mapping = mapping(f); break;
        case kRecipe: scale.recipe = jiRecipe(f); break;
      }
      pos[static_cast<size_t>(k)] = r_.valueStart();
    }
    m.require({kKind, kRef});
    // Keys that belong to another kind.
    static constexpr std::array<uint32_t, 3> kAllowed = {
        (1u << kKind) | (1u << kRef) | (1u << kN) | (1u << kEquave) | (1u << kEquaveCents),
        (1u << kKind) | (1u << kRef) | (1u << kN) | (1u << kGen) | (1u << kPeriod) | (1u << kPpe) | (1u << kRot) |
            (1u << kModmos) | (1u << kGenSeq) | (1u << kStretch) | (1u << kRegion),
        (1u << kKind) | (1u << kRef) | (1u << kDesc) | (1u << kPitches) | (1u << kMapping) |
            (1u << kRecipe)};
    for (int k = 0; k < kCount; ++k)
      if (m.has(k) && !(kAllowed[static_cast<size_t>(kind)] & (1u << k)))
        json::fail(PathSeg(&at, K[static_cast<size_t>(k)]),
                   "does not apply to a tuning of kind \"" + std::string(kKinds[static_cast<size_t>(kind)]) + "\"",
                   ErrorCode::InvalidArgument, pos[static_cast<size_t>(k)]);
    switch (kind) {
      case 0: {
        m.require({kN});
        const PathSeg nAt(&at, "n");
        if (n < 1 || n > std::numeric_limits<uint32_t>::max())
          json::fail(nAt, "EDO size must be in [1, 4294967295]", ErrorCode::InvalidArgument, pos[kN]);
        if (m.has(kEquave) == m.has(kEquaveCents))
          json::fail(at, "an EDO needs exactly one of \"equave\" and \"equaveCents\"", ErrorCode::InvalidArgument,
                     m.start());
        const int ek = m.has(kEquave) ? kEquave : kEquaveCents;
        Result<tuning::Edo> e = m.has(kEquave) ? tuning::Edo::make(static_cast<uint32_t>(n), *equave)
                                               : tuning::Edo::makeCents(static_cast<uint32_t>(n), equaveCents);
        if (!e) json::fail(PathSeg(&at, K[ek]), e.error().message, ErrorCode::InvalidArgument, pos[static_cast<size_t>(ek)]);
        d.system = std::move(e).value();
        break;
      }
      case 1:
        m.require({kGen, kN, kPeriod, kPpe, kRot, kModmos, kGenSeq, kStretch});
        if (n < std::numeric_limits<int32_t>::min() || n > std::numeric_limits<int32_t>::max())
          json::fail(PathSeg(&at, "n"), "must be a 32-bit integer", ErrorCode::InvalidArgument, pos[kN]);
        mos.n = static_cast<int32_t>(n);
        d.system = std::move(mos);
        break;
      default:
        m.require({kDesc, kPitches});
        d.system = std::move(scale);
        break;
    }
    checkAt(at, m.start(), detail::checkTuningDef(d));
    detail::dropStaleRecipe(d);  // only how the JI pane opens: no reason to refuse a file
    return d;
  }

  tuning::JiRecipe jiRecipe(const PathSeg& at) {  // TW.2a
    static constexpr std::string_view K[] = {"kind", "harmonics", "primodal", "fifths", "fiveLimit", "oddLimit", "ratios"};
    tuning::JiRecipe r;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case 0: r.kind = static_cast<tuning::JiKind>(name(f, kJiKinds, "kind")); break;
        case 1: {
          static constexpr std::string_view H[] = {"from", "to", "under", "repeatAtSpan"};
          Members hm(r_, f, H);
          for (int q; (q = hm.next()) >= 0;) {
            const PathSeg hf(&f, H[static_cast<size_t>(q)]);
            if (q == 0) r.harmonics.from = i32(hf);
            if (q == 1) r.harmonics.to = i32(hf);
            if (q == 2) r.harmonics.under = r_.readBool(hf);
            if (q == 3) r.harmonics.repeatAtSpan = r_.readBool(hf);
          }
          hm.require({0, 1, 2, 3});
          break;
        }
        case 2: {
          static constexpr std::string_view P[] = {"denominator", "notes", "primeLimit", "pins"};
          Members pm(r_, f, P);
          for (int q; (q = pm.next()) >= 0;) {
            const PathSeg pf(&f, P[static_cast<size_t>(q)]);
            if (q == 0) r.primodal.denominator = i32(pf);
            if (q == 1) r.primodal.notes = i32(pf);
            if (q == 2) r.primodal.primeLimit = i32(pf);
            if (q == 3) {
              r_.beginArray(pf);
              for (size_t i = 0; r_.nextElement(pf); ++i) r.primodal.pins.push_back(i32(PathSeg(&pf, i)));
            }
          }
          pm.require({0, 1, 2, 3});
          break;
        }
        case 3: {
          static constexpr std::string_view F[] = {"notes", "below"};
          Members fm(r_, f, F);
          for (int q; (q = fm.next()) >= 0;) {
            const PathSeg ff(&f, F[static_cast<size_t>(q)]);
            if (q == 0) r.fifths.notes = i32(ff);
            if (q == 1) r.fifths.below = i32(ff);
          }
          fm.require({0, 1});
          break;
        }
        case 4: r.fiveLimit = static_cast<tuning::JiFiveLimit>(name(f, kJiFiveLimits, "fiveLimit")); break;
        case 5: r.oddLimit = i32(f); break;
        case 6: {
          static constexpr std::string_view T[] = {"text", "equave"};
          Members tm(r_, f, T);
          for (int q; (q = tm.next()) >= 0;) {
            const PathSeg tf(&f, T[static_cast<size_t>(q)]);
            if (q == 0) r.ratios.text = str(tf);
            if (q == 1) {
              const std::optional<tuning::Rational> e = parseRatioText(str(tf));
              if (!e) r_.failValue(tf, "equave must be a ratio \"n/d\" of positive integers");
              r.ratios.equave = *e;
            }
          }
          tm.require({0, 1});
          break;
        }
      }
    }
    m.require({0, 1, 2, 3, 4, 5, 6});
    return r;
  }

  tuning::RegionHint region(const PathSeg& at) {
    static constexpr std::string_view K[] = {"perPeriodSize", "lowCents", "highCents"};
    tuning::RegionHint h;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 0) h.perPeriodSize = i32(f);
      if (k == 1) h.lowCents = r_.readDouble(f);
      if (k == 2) h.highCents = r_.readDouble(f);
    }
    m.require({0, 1, 2});
    return h;
  }

  std::vector<tuning::ScalaPitch> scalaPitches(const PathSeg& at) {
    std::vector<tuning::ScalaPitch> v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      const Reader::Kind k = r_.peek();
      if (k == Reader::Kind::String) {
        const std::string s = str(el);
        Result<tuning::ScalaPitch> p = tuning::parseScalaRatio(s);
        if (!p) r_.failValue(el, "scale pitch: " + p.error().message);
        v.push_back(std::move(p).value());
      } else if (k == Reader::Kind::Number) {
        v.push_back(tuning::ScalaPitch::fromCents(r_.readDouble(el)));
      } else {
        r_.failHere(el, "expected a ratio string like \"5/4\" or a number of cents", ErrorCode::Type);
      }
    }
    return v;
  }

  tuning::KeyboardMapping mapping(const PathSeg& at) {
    static constexpr std::string_view K[] = {"mapSize",      "firstKey",    "lastKey",            "middleKey",
                                             "referenceKey", "referenceHz", "formalOctaveDegree", "mapping"};
    tuning::KeyboardMapping k;
    Members m(r_, at, K);
    for (int q; (q = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(q)]);
      switch (q) {
        case 0: k.mapSize = i32(f); break;
        case 1: k.firstKey = i32(f); break;
        case 2: k.lastKey = i32(f); break;
        case 3: k.middleKey = i32(f); break;
        case 4: k.referenceKey = i32(f); break;
        case 5: k.referenceHz = r_.readDouble(f); break;
        case 6: k.formalOctaveDegree = i32(f); break;
        case 7:
          r_.beginArray(f);
          for (size_t i = 0; r_.nextElement(f); ++i) {
            const PathSeg el(&f, i);
            if (r_.peek() == Reader::Kind::Null) {
              r_.readNull(el);
              k.mapping.push_back(tuning::kUnmappedKey);
            } else {
              const int32_t e = i32(el);
              if (e == tuning::kUnmappedKey) r_.failValue(el, "degree out of range (use null for an unmapped key)");
              k.mapping.push_back(e);
            }
          }
          break;
      }
    }
    m.require({0, 1, 2, 3, 4, 5, 6, 7});
    checkAt(at, m.start(), tuning::validateKbm(k));
    return k;
  }

  // GL.5: "off" or {"main": id} (absent: Inherit).
  GrooveAssignment grooveAssignment(const PathSeg& at) {
    if (r_.peek() == Reader::Kind::String) {
      if (str(at) != "off") r_.failValue(at, "groove must be \"off\" or {\"main\": id}");
      return GrooveAssignment::off();
    }
    static constexpr std::string_view K[] = {"main"};
    GrooveAssignment a;
    Members m(r_, at, K);
    while (m.next() >= 0) a = GrooveAssignment::mainGroove(GrooveId{ref(PathSeg(&at, K[0]))});
    m.require({0});
    return a;
  }

  TuningAssignment assignment(const PathSeg& at) {
    if (r_.peek() == Reader::Kind::String) {
      if (str(at) != "inherit") r_.failValue(at, "tuning must be \"inherit\" or {\"main\": id}");
      return TuningAssignment::inherit();
    }
    static constexpr std::string_view K[] = {"main"};  // TU.3: no private tunings
    TuningAssignment a;
    Members m(r_, at, K);
    while (m.next() >= 0) a = TuningAssignment::mainTuning(TuningId{ref(PathSeg(&at, K[0]))});
    m.require({0});
    return a;
  }

  // ---- Tracks ----
  std::vector<TrackPtr> trackArray(const PathSeg& at, TrackList list, uint32_t depth) {
    std::vector<TrackPtr> v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) v.push_back(track(PathSeg(&at, i), list, depth));
    return v;
  }

  TrackPtr track(const PathSeg& at, TrackList list, uint32_t depth) {
    static constexpr std::string_view K[] = {"id",      "kind",      "name",  "colour",       "active",
                                             "tuning",  "mixer",     "lanes", "clips",        "children",
                                             "devices", "noteInput", "takes", "auditionTake", "frozen", "groove"};
    enum { kId, kKind, kName, kColour, kActive, kTuning, kMixer, kLanes, kClips, kChildren, kDevices, kNoteInput, kTakes,
           kAudition, kFrozen, kGroove };
    auto t = std::make_shared<Track>();
    std::array<size_t, std::size(K)> pos{};
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case kId: t->id = TrackId{defineId(f)}; break;
        case kKind: t->kind = static_cast<TrackKind>(name(f, kTrackKindNames, "track kind")); break;
        case kName: t->name = str(f); break;
        case kColour: t->colour = colour(f); break;
        case kActive: t->active = r_.readBool(f); break;
        case kTuning: t->tuning = assignment(f); break;
        case kMixer: t->mixer = mixer(f); break;
        case kLanes: t->lanes = lanes(f); break;
        case kClips: t->clips = clips(f); break;
        case kChildren:
          if (depth + 1 > kMaxTrackDepth)
            r_.failHere(f, "groups nested more than " + std::to_string(kMaxTrackDepth) + " levels deep",
                        ErrorCode::InvalidArgument);
          t->children = trackArray(f, TrackList::Main, depth + 1);
          break;
        case kDevices: t->devices = devices(f); break;
        case kNoteInput: t->noteInput = noteInput(f); break;  // T6.1
        case kTakes: t->takes = takeLanes(f); break;
        case kAudition: t->auditionTake = LaneId{ref(f)}; break;
        case kFrozen: t->frozen = r_.readBool(f); break;  // FZ.1
        case kGroove: t->groove = grooveAssignment(f); break;  // GL.5
      }
      pos[static_cast<size_t>(k)] = r_.valueStart();
    }
    m.require({kId, kKind, kName, kColour, kActive, kMixer, kDevices});  // (AQ.4: no "tuning": it inherits)
    auto failKey = [&](int k, std::string msg) {
      json::fail(PathSeg(&at, K[static_cast<size_t>(k)]), std::move(msg), ErrorCode::InvalidArgument,
                 pos[static_cast<size_t>(k)]);
    };
    const TrackKind kind = t->kind;
    switch (list) {
      case TrackList::Main:
        if (kind != TrackKind::Midi && kind != TrackKind::Group && kind != TrackKind::Audio)
          failKey(kKind, "must be \"midi\", \"audio\" or \"group\" here");
        break;
      case TrackList::Returns:
        if (kind != TrackKind::Return) failKey(kKind, "must be \"return\" here");
        break;
      case TrackList::Master:
        if (kind != TrackKind::Master) failKey(kKind, "must be \"master\" here");
        break;
    }
    if (m.has(kChildren) && kind != TrackKind::Group) failKey(kChildren, "only groups have child tracks");
    if (m.has(kClips) && kind != TrackKind::Midi && kind != TrackKind::Audio)
      failKey(kClips, "only MIDI and audio tracks hold clips");
    for (const ClipSlot& c : t->clips)  // T5.3
      if ((kind == TrackKind::Audio) != c.isAudio())
        failKey(kClips, kind == TrackKind::Audio ? "an audio track holds audio clips only" : "a MIDI track holds note clips only");
    // TMM.13-fix1 M8: at the device it is about ($.tracks[0].devices[3]).
    std::vector<size_t> where;
    if (Status s = detail::checkChain(kind, t->devices, &where); !s) {
      const PathSeg listAt(&at, K[static_cast<size_t>(kDevices)]);
      if (where.empty()) json::fail(listAt, s.error().message, ErrorCode::InvalidArgument, pos[static_cast<size_t>(kDevices)]);
      json::fail(PathSeg(&listAt, where.front()), s.error().message, ErrorCode::InvalidArgument, pos[static_cast<size_t>(kDevices)]);
    }
    for (size_t i = 0; i < t->devices.size(); ++i)  // GU.3: a panel binds what is inside its group
      if (const DevicePtr& d = t->devices[i]; d->panel)
        if (std::string why = bindingsProblem(t->devices, d->id, *d->panel); !why.empty()) {
          const PathSeg listAt(&at, K[static_cast<size_t>(kDevices)]);
          json::fail(PathSeg(&listAt, i), why, ErrorCode::InvalidArgument, pos[static_cast<size_t>(kDevices)]);
        }
    if (t->tuning.mode != TuningMode::Inherit && kind != TrackKind::Midi && kind != TrackKind::Group &&
        kind != TrackKind::Audio)
      failKey(kTuning, "only MIDI, audio and group tracks have a tuning");
    const Mixer& mx = t->mixer;
    if (Status s = detail::checkRecordInputs(kind, mx); !s) failKey(kMixer, s.error().message);  // T6.1
    if (m.has(kNoteInput) && kind != TrackKind::Midi) failKey(kNoteInput, "only MIDI tracks take note input");
    if (t->frozen && kind != TrackKind::Midi && kind != TrackKind::Audio)
      failKey(kFrozen, "only MIDI and audio tracks can be frozen");  // FZ.1
    if (m.has(kTakes) && kind != TrackKind::Midi && kind != TrackKind::Audio)
      failKey(kTakes, "only MIDI and audio tracks have take lanes");
    for (const TakeLanePtr& l : t->takes)
      for (const ClipSlot& c : l->clips)
        if ((kind == TrackKind::Audio) != c.isAudio())
          failKey(kTakes, kind == TrackKind::Audio ? "an audio track holds audio clips only" : "a MIDI track holds note clips only");
    for (size_t i = 0; i < t->takes.size(); ++i)
      for (size_t j = 0; j < i; ++j)
        if (t->takes[i]->id == t->takes[j]->id) failKey(kTakes, "two take lanes with one id");
    if (t->auditionTake.valid() && t->takeIndex(t->auditionTake) < 0)
      failKey(kAudition, "the audition take is not a take lane of this track");
    if (!mx.sends.empty() && !detail::trackHasSends(kind)) failKey(kMixer, "this track has no sends");
    if (kind == TrackKind::Master) {
      if (!t->active) failKey(kActive, "the master track cannot be deactivated");
      if (mx.mute || mx.solo) failKey(kMixer, "the master track has no mute or solo");
      if (mx.output.kind != OutputKind::Default) failKey(kMixer, "the master's output is the device (\"default\")");
    }
    return t;
  }

  // T4.1: the device list (checked as a whole by checkList when the track is read). "rack" (index 8) is refused: a rack
  // is a group of chain groups (GU.9; no conversion of older files). GU.11: so are "source" / "crlf" (6, 7: a device's
  // own patch text) and "chainInput" (11: a native engine's main input is its type's).
  static constexpr std::string_view kDeviceKeys[] = {"id",       "patch",  "kind", "active", "params",
                                                     "settings", "source", "crlf", "rack", "name", "meta",
                                                     "chainInput", "group", "curves", "panel", "default", "plugin",
                                                     "editorSize", "configured", "module", "preset"};

  std::vector<DevicePtr> devices(const PathSeg& listAt) {
    std::vector<DevicePtr> list;
    r_.beginArray(listAt);
    for (size_t i = 0; r_.nextElement(listAt); ++i) {
      const PathSeg el(&listAt, i);
      auto d = std::make_shared<Device>();
      Members m(r_, el, kDeviceKeys);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg key(&el, kDeviceKeys[static_cast<size_t>(k)]);
        if (k == 8) r_.failValue(key, "racks are groups since GU.9: this file holds an old rack");
        if (k == 6 || k == 7) r_.failValue(key, "a block has no patch text of its own since GU.11: this file holds a user device");
        if (k == 11) r_.failValue(key, "a native engine's main input is its type's since GU.11");
        deviceKey(k, key, *d);
      }
      finishDevice(el, m, *d);
      list.push_back(std::move(d));
    }
    return list;
  }

  void deviceKey(int k, const PathSeg& f, Device& d) {
    switch (k) {
      case 0: d.id = DeviceId{defineId(f)}; break;
      case 1:
        d.patch = str(f);
        if (d.patch.empty()) r_.failValue(f, "must not be empty");
        break;
      case 2: d.kind = static_cast<DeviceKind>(name(f, kDeviceKindNames, "device kind")); break;
      case 3: d.active = r_.readBool(f); break;
      case 4: d.params = deviceValues(f); break;
      case 5: d.settings = deviceValues(f); break;
      case 9: d.name = str(f); break;  // T4.17 (schema 8)
      case 10: d.meta = metaMap(f); break;  // TMM.3 (schema 10)
      // (TX.patching's "free", schema 13 … 16, is gone: TX.all-free's migration 16 → 17 wires the chain instead.)
      case 12: d.group = DeviceId{ref(f)}; break;  // TX.groups (schema 14); checkList: a group of the same list
      case 13: d.curves = paramCurves(f); break;  // GU.1 (schema 20; TX.knob-curves' names: schema 16 … 19)
      case 14: d.panel = panelObject(f); break;  // GU.3 (schema 21)
      case 15: d.defaultPosition = r_.readDouble(f); break;  // TX.reset-default (checkList: value blocks, [0, 1])
      case 16: d.plugin = pluginObject(f); break;  // VP.4 (checkList: plugin devices only)
      case 17: {  // PB.5: [w, h] (checkList: plugin devices, kMinEditorSize … kMaxEditorSize)
        float wh[2] = {0.0f, 0.0f};
        size_t n = 0;
        r_.beginArray(f);
        for (size_t i = 0; r_.nextElement(f); ++i) {
          if (n == 2) r_.failHere(PathSeg(&f, i), "an editor size is [w, h]", ErrorCode::InvalidArgument);
          wh[n++] = r_.readFloat(PathSeg(&f, i));
        }
        if (n != 2) r_.failHere(f, "an editor size is [w, h]", ErrorCode::InvalidArgument);
        d.editorW = wh[0];
        d.editorH = wh[1];
        break;
      }
      case 20: d.preset = str(f); break;  // PS.1
      case 19: d.module = str(f); break;  // RD.1 (checkList: groups only)
      case 18: {  // PB.7: plugin param ids (checkList: plugin devices, each once)
        r_.beginArray(f);
        for (size_t i = 0; r_.nextElement(f); ++i) {
          const int64_t v = r_.readInt(PathSeg(&f, i));
          if (v < 0 || v > 0xFFFFFFFFll) r_.failHere(PathSeg(&f, i), "a plugin param id is 0 … 4294967295", ErrorCode::InvalidArgument);
          d.configured.push_back(static_cast<uint32_t>(v));
        }
        break;
      }
    }
  }

  // VP.4: the writer's pluginObject.
  PluginRefPtr pluginObject(const PathSeg& at) {
    static constexpr std::string_view kKeys[] = {"format", "uid", "name", "vendor", "version", "path",
                                                 "io",     "latency", "tail", "state", "params", "noteTuning",
                                                 "noteTuningVerified"};
    PluginRef r;
    Members m(r_, at, kKeys);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, kKeys[static_cast<size_t>(k)]);
      switch (k) {
        case 0: r.format = str(f); break;
        case 1: r.uid = str(f); break;
        case 2: r.name = str(f); break;
        case 3: r.vendor = str(f); break;
        case 4: r.version = str(f); break;
        case 5: r.path = str(f); break;
        case 6: {
          uint32_t* io[] = {&r.mainIn, &r.mainOut, &r.sidechainIn, &r.noteIn};
          r_.beginArray(f);
          size_t i = 0;
          for (; r_.nextElement(f); ++i) {
            const uint32_t v = u32(f);
            if (i < 4) *io[i] = v;
          }
          if (i != 4) r_.failValue(f, "four channel / port counts");
          break;
        }
        case 7: r.latency = u32(f); break;
        case 8: r.tail = u32(f); break;
        case 9: r.state = str(f); break;
        case 11: r.noteTuning = r_.readBool(f); break;  // VP.5
        case 12: r.noteTuningVerified = r_.readBool(f); break;  // VP.13a
        case 10: {
          r_.beginArray(f);
          for (size_t i = 0; r_.nextElement(f); ++i) {
            const PathSeg el(&f, i);
            PluginParamRef p;
            r_.beginArray(el);
            size_t j = 0;
            for (; r_.nextElement(el); ++j) {
              switch (j) {
                case 0: p.id = u32(el); break;
                case 1: p.name = str(el); break;
                case 2: p.defaultValue = r_.readDouble(el); break;
                case 3: p.steps = i32(el); break;
                case 4: p.flags = u32(el); break;
                default: r_.failValue(el, "a plugin param is [id, name, default, steps, flags]");
              }
            }
            if (j != 5) r_.failValue(el, "a plugin param is [id, name, default, steps, flags]");
            r.params.push_back(std::move(p));
          }
          break;
        }
      }
    }
    m.require({0, 1, 6, 10});
    return std::make_shared<const PluginRef>(std::move(r));
  }

  // ---- Meta modules (TMM.3, schema 10) ----
  MetaMapPtr metaMap(const PathSeg& at) {
    MetaMap m;
    r_.beginObject(at);
    std::string_view key;
    std::string path;  // outlives the PathSeg that names it
    while (r_.nextKey(at, key)) {
      path.assign(key);
      const PathSeg f(&at, path);
      if (!meta::validPath(path)) r_.failValue(f, "'" + path + "' is not a meta module path");
      MetaEntry e;
      e.path = path;
      e.instance = metaInstance(f);
      m.push_back(std::move(e));
    }
    if (m.empty()) r_.failValue(at, "must not be empty");
    std::sort(m.begin(), m.end(), [](const MetaEntry& a, const MetaEntry& b) { return a.path < b.path; });
    for (size_t i = 1; i < m.size(); ++i)
      if (m[i - 1].path == m[i].path) r_.failValue(at, "meta module '" + m[i].path + "' twice");
    return std::make_shared<const MetaMap>(std::move(m));
  }

  MetaInstance metaInstance(const PathSeg& at) {
    static constexpr std::string_view K[] = {"type", "version", "params", "settings", "data", "laneValues", "laneData"};
    Members mm(r_, at, K);
    MetaInstance inst;
    for (int k; (k = mm.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case 0: inst.type = str(f); break;
        case 1: inst.version = u32(f); break;
        case 2: inst.params = deviceValues(f); break;
        case 3: inst.settings = deviceValues(f); break;
        case 4: inst.data = std::make_shared<const meta::DataValue>(dataValue(f, 0)); break;
        case 5: inst.laneValues = deviceValues(f); break;  // SL.5
        case 6: {
          r_.beginObject(f);
          std::string_view key;
          std::string lane;  // outlives the PathSeg that names it
          while (r_.nextKey(f, key)) {
            lane.assign(key);
            const PathSeg l(&f, lane);
            uint32_t v = 0;
            const bool digits = !lane.empty() && lane.size() <= 2 && std::all_of(lane.begin(), lane.end(), [](char c) { return c >= '0' && c <= '9'; });
            if (digits) v = static_cast<uint32_t>(std::stoul(lane));
            if (!digits || v >= kMaxLaneTabs) r_.failValue(l, "a lane is 0 … " + std::to_string(kMaxLaneTabs - 1));
            inst.laneData.push_back(MetaLaneData{v, std::make_shared<const meta::DataValue>(dataValue(l, 0))});
          }
          std::sort(inst.laneData.begin(), inst.laneData.end(), [](const MetaLaneData& a, const MetaLaneData& b) { return a.lane < b.lane; });
          for (size_t i = 1; i < inst.laneData.size(); ++i)
            if (inst.laneData[i - 1].lane == inst.laneData[i].lane) r_.failValue(f, "lane " + std::to_string(inst.laneData[i].lane) + " twice");
          break;
        }
      }
    }
    mm.require({0, 1});
    const PathSeg tat(&at, "type"), vat(&at, "version");
    const meta::Type* t = meta::findType(inst.type);
    if (t == nullptr) r_.failValue(tat, "unknown meta module type '" + inst.type + "'", ErrorCode::Unsupported);
    if (inst.version == 0) r_.failValue(vat, "must be at least 1");
    if (inst.version != t->version)
      r_.failValue(vat, std::string(inst.version > t->version ? "the state was saved by a newer pqdaw (" : "the state is too old (") + inst.type +
                            " version " + std::to_string(inst.version) + "; this build reads " + std::to_string(t->version) + ")",
                   ErrorCode::Unsupported);
    return inst;
  }

  meta::DataValue dataValue(const PathSeg& at, int depth) {
    using RK = json::Reader::Kind;
    if (depth > 64) r_.failHere(at, "meta data nests deeper than 64 levels", ErrorCode::InvalidArgument);
    switch (r_.peek()) {
      case RK::Number: {
        const double v = r_.readDouble(at);
        if (!std::isfinite(v)) r_.failValue(at, "must be finite");
        return meta::DataValue::num(v);
      }
      case RK::String: return meta::DataValue::str(str(at));
      case RK::Null: r_.readNull(at); return {};
      case RK::Array: {
        std::vector<meta::DataValue> items;
        r_.beginArray(at);
        for (size_t i = 0; r_.nextElement(at); ++i) items.push_back(dataValue(PathSeg(&at, i), depth + 1));
        return meta::DataValue::list(std::move(items));
      }
      case RK::Object: {
        r_.beginObject(at);
        std::string_view k;
        std::vector<std::pair<std::string, meta::DataValue>> fields;
        bool floats = false;
        meta::DataValue out;
        std::string name;
        while (r_.nextKey(at, k)) {
          name.assign(k);
          const PathSeg f(&at, name);
          if (name == "$f32") {
            if (!fields.empty() || floats) r_.failValue(f, "\"$f32\" is a sample array's only key");
            floats = true;
            out.kind = meta::DataValue::Kind::Floats;
            if (!meta::decodeFloats(str(f), out.floats)) r_.failValue(f, "not base64 float32 samples");
            for (const float x : out.floats)
              if (!std::isfinite(x)) r_.failValue(f, "a sample is not finite");
            continue;
          }
          if (floats) r_.failValue(f, "\"$f32\" is a sample array's only key");
          fields.emplace_back(name, dataValue(f, depth + 1));
        }
        if (floats) return out;
        std::vector<std::string_view> names;
        for (const auto& fl : fields) names.push_back(fl.first);
        std::sort(names.begin(), names.end());
        for (size_t i = 1; i < names.size(); ++i)
          if (names[i - 1] == names[i]) r_.failValue(at, "field '" + std::string(names[i]) + "' twice");
        meta::DataValue rec = meta::DataValue::record(std::move(fields));
        if (std::string p = meta::dataProblem(rec); !p.empty()) r_.failValue(at, p);
        return rec;
      }
      default: r_.failHere(at, "a meta data value is a number, string, array, object or {\"$f32\": …}", ErrorCode::InvalidArgument);
    }
  }

  void finishDevice(const PathSeg& el, const Members& m, Device& d) {
    m.require({0, 1});  // (OPT H7: no "kind": an audio effect)
    // TMM.3: meta state checked as the commands check it (type, version, names, data; a chain meta device's kind).
    if (d.meta || isMetaDevice(d)) {
      const PathSeg mat(&el, d.meta ? "meta" : "patch");
      if (d.meta)
        for (const MetaEntry& e : *d.meta) check(PathSeg(&mat, e.path), detail::checkMetaInstance(d, e.path, e.instance));
      check(mat, detail::checkDeviceMeta(d));
    }
  }


  // T5.3: the sample table, sorted by id in the file.
  std::shared_ptr<const SampleList> sampleList(const PathSeg& at) {
    SampleList v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      static constexpr std::string_view K[] = {"id", "path", "name", "hash", "size", "frames", "rate", "channels"};
      SampleRef s;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        switch (k) {
          case 0: s.id = SampleId{defineId(f)}; break;
          case 1: s.path = str(f); break;
          case 2: s.displayName = str(f); break;
          case 3: {
            const std::optional<uint64_t> h = parseHashText(str(f));
            if (!h) r_.failValue(f, "hash must be 16 lower-case hex digits");
            s.contentHash = *h;
            break;
          }
          case 4: {
            const int64_t bytes = r_.readInt(f);
            if (bytes < 0) r_.failValue(f, "size must be >= 0");
            s.size = static_cast<uint64_t>(bytes);
            break;
          }
          case 5: s.frames = r_.readInt(f); break;
          case 6: s.rate = r_.readDouble(f); break;
          case 7: s.channels = u32(f); break;
        }
      }
      m.require({0, 1, 2, 3, 4, 5, 6, 7});
      check(el, detail::checkSampleRef(s));
      if (!v.empty() && !(v.back().id < s.id)) r_.failValue(PathSeg(&el, "id"), "samples must be sorted by id");
      v.push_back(std::move(s));
    }
    return v.empty() ? nullptr : std::make_shared<const SampleList>(std::move(v));
  }

  // T4.7: the wires, sorted by id in the file (ends are checked against the devices in validate()).
  std::shared_ptr<const WireList> wireList(const PathSeg& at) {
    WireVec v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      // TMM.10-fix2 (schema 12): "notes" (a track's note source) instead of "from".
      // MD.1: "law": "depth" (with its "amount", and "bipolar": true when bipolar); none: a Raw wire (no amount).
      // TX.groups-fix1 (schema 15): "chain": true for a grouped series' chain link.
      // TX.all-free (schema 17): "mixer" (a track's mixer input) instead of "to"; "port" / "param" "" are main ports.
      // RT.1 (schema 23): "audioIn" (an audio track's Audio In) instead of "to"; "mixerOut" (a track's mixer output)
      // instead of "from".
      static constexpr std::string_view K[] = {"id",     "from",    "port",  "to",  "param",   "amount",  "reducer", "notes",
                                               "law",    "chain",   "mixer", "single", "tap", "audioIn", "mixerOut",
                                               "bipolar", "normal", "route"};
      Wire w;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        switch (k) {
          case 0: w.id = WireId{defineId(f)}; break;
          case 1: w.from = DeviceId{ref(f)}; break;
          case 2: w.port = str(f); break;
          case 3: w.to = DeviceId{ref(f)}; break;
          case 4: w.param = str(f); break;
          case 5: w.amount = r_.readDouble(f); break;
          case 6: w.reducer = static_cast<WireReducer>(name(f, kWireReducerNames, "wire reducer")); break;
          case 7: w.noteSource = TrackId{ref(f)}; break;
          case 8: w.law = static_cast<WireLaw>(name(f, kWireLawNames, "wire law")); break;
          case 9: w.chain = r_.readBool(f); break;
          case 10: w.mixer = TrackId{ref(f)}; break;
          case 11: w.single = r_.readBool(f); break;  // IG.1-2 (schema 19)
          case 12: w.tap = r_.readFloat(f); break;    // TL.1 (checkWire: a source wire's, finite)
          case 13: w.recordInput = TrackId{ref(f)}; break;  // RT.1 (schema 23)
          case 14: w.mixerOut = TrackId{ref(f)}; break;     // RT.1 (schema 23)
          case 15: w.bipolar = r_.readBool(f); break;       // MD.1
          case 16: w.normal = r_.readBool(f); break;        // MX.5
          case 17: {                                         // CB.1 (checkWire: finite, ≤ 16 stretches)
            std::vector<float> rv;
            r_.beginArray(f);
            for (size_t j = 0; r_.nextElement(f); ++j) rv.push_back(r_.readFloat(PathSeg(&f, j)));
            if (rv.empty() || rv.size() % 4 != 0) r_.failValue(f, "a wire's route is four offsets per stretch (mid, first, rail, last)");
            for (size_t j = 0; j + 3 < rv.size(); j += 4) w.route.push_back({rv[j], rv[j + 1], rv[j + 2], rv[j + 3]});
            break;
          }
        }
      }
      if (int{m.has(1)} + int{m.has(7)} + int{m.has(14)} > 1)
        json::fail(el, "a wire has one of \"from\" (a device), \"notes\" (a note source), \"mixerOut\" (a mixer's output)");
      if (int{m.has(3)} + int{m.has(10)} + int{m.has(13)} > 1)
        json::fail(el, "a wire has one of \"to\" (a device), \"mixer\" (a track's mixer), \"audioIn\" (an Audio In)");
      m.require({0});  // (OPT H7: no "port" / "param": the main ones)
      if (!m.has(10) && !m.has(13)) m.require({3});
      if (w.depth()) m.require({5});
      else if (m.has(5) || m.has(15)) json::fail(el, "a Raw wire has no \"amount\" or \"bipolar\"");
      if (!m.has(7) && !m.has(14)) m.require({1});
      check(el, detail::checkWire(w));
      if (!v.empty() && !(v.back().id < w.id)) r_.failValue(PathSeg(&el, "id"), "wires must be sorted by id");
      v.push_back(std::move(w));
    }
    return v.empty() ? nullptr : std::make_shared<const WireList>(std::move(v));
  }

  // {param: {curve}, …} (GU.1, schema 20): any key order in the file; sorted in the model.
  std::vector<ControlCurve> paramCurves(const PathSeg& at) {
    std::vector<ControlCurve> v;
    r_.beginObject(at);
    std::string_view key;
    while (r_.nextKey(at, key)) {
      ControlCurve c;
      c.param = std::string(key);
      const PathSeg f(&at, c.param);
      check(f, detail::checkDeviceValue(c.param, std::nullopt));
      c.curve = curves_.shared(curveObject(f));
      v.push_back(std::move(c));
    }
    std::sort(v.begin(), v.end(), [](const ControlCurve& a, const ControlCurve& b) { return a.param < b.param; });
    for (size_t i = 1; i < v.size(); ++i)
      if (v[i - 1].param == v[i].param) r_.failHere(PathSeg(&at, v[i].param), "duplicate key");
    return v;
  }

  // GU.3: the encoder's panelObject. The panel's own rules are checkList's (checkPanel); its bindings are checked
  // against the group's track once the track is read.
  PanelPtr panelObject(const PathSeg& at) {
    static constexpr std::string_view K[] = {"size", "elements", "fit"};
    Panel p;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 2) {  // SM.9 (optional)
        p.fit = r_.readBool(f);
        continue;
      }
      if (k == 0) {
        float v[2] = {};
        size_t n = 0;
        r_.beginArray(f);
        for (size_t j = 0; r_.nextElement(f); ++j) {
          if (n == 2) r_.failHere(PathSeg(&f, j), "a size is [w, h]", ErrorCode::InvalidArgument);
          v[n++] = r_.readFloat(PathSeg(&f, j));
        }
        if (n != 2) r_.failHere(f, "a size is [w, h]", ErrorCode::InvalidArgument);
        p.width = v[0];
        p.height = v[1];
      } else {
        r_.beginArray(f);
        for (size_t i = 0; r_.nextElement(f); ++i) p.elements.push_back(panelElement(PathSeg(&f, i)));
      }
    }
    m.require({0, 1});
    if (p.elements.empty()) r_.failValue(at, "a panel has elements (omit it for none)");
    return std::make_shared<const Panel>(std::move(p));
  }

  PanelElement panelElement(const PathSeg& at) {
    static constexpr std::string_view K[] = {"id", "kind", "rect", "bind", "style", "when"};
    PanelElement e;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case 0: e.id = u32(f); break;
        case 1: e.kind = str(f); break;
        case 2: {
          float v[4] = {};
          size_t n = 0;
          r_.beginArray(f);
          for (size_t j = 0; r_.nextElement(f); ++j) {
            if (n == 4) r_.failHere(PathSeg(&f, j), "a rect is [x, y, w, h]", ErrorCode::InvalidArgument);
            v[n++] = r_.readFloat(PathSeg(&f, j));
          }
          if (n != 4) r_.failHere(f, "a rect is [x, y, w, h]", ErrorCode::InvalidArgument);
          e.x = v[0], e.y = v[1], e.w = v[2], e.h = v[3];
          break;
        }
        case 3:
          r_.beginArray(f);
          for (size_t j = 0; r_.nextElement(f); ++j) e.bindings.push_back(panelBinding(PathSeg(&f, j)));
          break;
        case 4: {
          r_.beginObject(f);
          std::string_view key;
          while (r_.nextKey(f, key)) {
            StyleField sf;
            sf.name = std::string(key);
            const PathSeg sat(&f, sf.name);
            if (r_.peek() == json::Reader::Kind::String) {
              sf.isText = true;
              r_.readString(sat, sf.text);
            } else {
              sf.number = r_.readDouble(sat);
            }
            e.style.push_back(std::move(sf));
          }
          std::sort(e.style.begin(), e.style.end(), [](const StyleField& a, const StyleField& b) { return a.name < b.name; });
          for (size_t i = 1; i < e.style.size(); ++i)
            if (e.style[i - 1].name == e.style[i].name) r_.failHere(PathSeg(&f, e.style[i].name), "duplicate key");
          break;
        }
        case 5: {
          static constexpr std::string_view W[] = {"element", "values", "more", "all"};
          static constexpr std::string_view T[] = {"element", "values"};
          Visibility v;
          Members wm(r_, f, W);
          for (int j; (j = wm.next()) >= 0;) {
            const PathSeg g(&f, W[static_cast<size_t>(j)]);
            if (j == 0) {
              v.element = u32(g);
            } else if (j == 1) {
              r_.beginArray(g);
              for (size_t q = 0; r_.nextElement(g); ++q) v.values.push_back(r_.readDouble(PathSeg(&g, q)));
            } else if (j == 2) {  // AP.6: further sources
              r_.beginArray(g);
              for (size_t q = 0; r_.nextElement(g); ++q) {
                const PathSeg ts(&g, q);
                VisibilityTerm t;
                Members tm(r_, ts, T);
                for (int tk; (tk = tm.next()) >= 0;) {
                  const PathSeg h(&ts, T[static_cast<size_t>(tk)]);
                  if (tk == 0) {
                    t.element = u32(h);
                  } else {
                    r_.beginArray(h);
                    for (size_t z = 0; r_.nextElement(h); ++z) t.values.push_back(r_.readDouble(PathSeg(&h, z)));
                  }
                }
                tm.require({0, 1});
                v.more.push_back(std::move(t));
              }
            } else {
              v.all = r_.readBool(g);
            }
          }
          wm.require({0, 1});
          e.when = std::move(v);
          break;
        }
      }
    }
    m.require({0, 1, 2});
    return e;
  }

  Binding panelBinding(const PathSeg& at) {
    static constexpr std::string_view K[] = {"kind", "device", "name", "meta"};
    static constexpr std::array<std::string_view, 7> kKinds = {"none", "control", "setting", "data", "signal", "panel", "input"};
    Binding b;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case 0: b.kind = static_cast<BindingKind>(name(f, kKinds, "a binding's kind")); break;
        case 1: b.device = DeviceId{ref(f)}; break;
        case 2: b.name = str(f); break;
        case 3: b.meta = str(f); break;
      }
    }
    m.require({0});
    return b;
  }

  double pairElement(const PathSeg& el, size_t& n, double (&v)[2]) {
    if (n == 2) r_.failHere(el, "a pair has two numbers", ErrorCode::InvalidArgument);
    return v[n++] = r_.readDouble(el);
  }

  dsp::Curve curveObject(const PathSeg& at) {  // GU.1: the encoder's curveObject
    static constexpr std::string_view K[] = {"min",    "max",    "unit",   "digits",    "step",   "mode",
                                             "output", "preset", "presetArg", "points", "shapes", "detents"};
    dsp::Curve c;
    std::vector<dsp::CurvePoint> pts;
    std::vector<dsp::CurveSegment> segs;
    std::vector<int64_t> detents;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case 0: c.min = r_.readDouble(f); break;
        case 1: c.max = r_.readDouble(f); break;
        case 2: c.unit = static_cast<dsp::CurveUnit>(name(f, kCurveUnitNames, "a curve's unit")); break;
        case 3: {
          const int64_t d = r_.readInt(f);
          if (d < 0 || d > 9) r_.failValue(f, "digits are 0 … 9");
          c.digits = static_cast<int8_t>(d);
          break;
        }
        case 4: c.step = r_.readDouble(f); break;
        case 5: c.mode = static_cast<dsp::CurveMode>(name(f, kCurveModeNames, "a curve's mode")); break;
        case 6: c.output = static_cast<dsp::CurveOutput>(name(f, kCurveOutputNames, "a curve's output")); break;
        case 7: c.preset = static_cast<dsp::CurvePreset>(name(f, kCurvePresetNames, "a curve's preset")); break;
        case 8: c.presetArg = r_.readDouble(f); break;
        case 9:
          r_.beginArray(f);
          for (size_t i = 0; r_.nextElement(f); ++i) {
            const PathSeg el(&f, i);
            double v[2] = {};
            size_t n = 0;
            r_.beginArray(el);
            for (size_t j = 0; r_.nextElement(el); ++j) pairElement(PathSeg(&el, j), n, v);
            if (n != 2) r_.failHere(el, "a point is [t, y]", ErrorCode::InvalidArgument);
            pts.push_back({v[0], v[1]});
          }
          break;
        case 10:
          r_.beginArray(f);
          for (size_t i = 0; r_.nextElement(f); ++i) {
            const PathSeg el(&f, i);
            dsp::CurveSegment seg;
            size_t n = 0;
            r_.beginArray(el);
            for (size_t j = 0; r_.nextElement(el); ++j) {
              const PathSeg e2(&el, j);
              if (n == 0) seg.shape = static_cast<dsp::CurveShape>(name(e2, kCurveShapeNames, "a segment's shape"));
              else if (n == 1) seg.bend = r_.readDouble(e2);
              else r_.failHere(e2, "a shape is [shape, bend]", ErrorCode::InvalidArgument);
              ++n;
            }
            if (n != 2) r_.failHere(el, "a shape is [shape, bend]", ErrorCode::InvalidArgument);
            segs.push_back(seg);
          }
          break;
        case 11:  // TX.detent
          r_.beginArray(f);
          for (size_t i = 0; r_.nextElement(f); ++i) detents.push_back(r_.readInt(PathSeg(&f, i)));
          break;
      }
    }
    m.require({0, 1, 7, 9, 10});
    if (segs.empty() || segs.size() > dsp::kMaxCurveSegments || pts.size() != segs.size() + 1)
      r_.failHere(at, "a curve has 1 … 16 shapes and one point more", ErrorCode::InvalidArgument);
    c.segments = static_cast<uint8_t>(segs.size());
    for (size_t i = 0; i < pts.size(); ++i) c.points[i] = pts[i];
    for (const int64_t d : detents) {
      if (d < 1 || d >= static_cast<int64_t>(segs.size()))
        r_.failHere(PathSeg(&at, "detents"), "a detent is an interior point's index", ErrorCode::InvalidArgument);
      c.points[static_cast<size_t>(d)].detent = true;
    }
    for (size_t i = 0; i < segs.size(); ++i) c.shapes[i] = segs[i];
    for (size_t i = pts.size(); i < c.points.size(); ++i) c.points[i] = {};
    for (size_t i = segs.size(); i < c.shapes.size(); ++i) c.shapes[i] = {};
    if (!dsp::validCurve(c)) r_.failHere(at, "not a valid curve (points from t = 0 to 1, increasing; y in [0, 1])", ErrorCode::InvalidArgument);
    return c;
  }

  std::vector<DeviceValue> deviceValues(const PathSeg& at) {
    std::vector<DeviceValue> v;
    r_.beginObject(at);
    std::string_view key;
    while (r_.nextKey(at, key)) {
      DeviceValue x;
      x.name = std::string(key);
      const PathSeg f(&at, x.name);
      x.value = r_.readDouble(f);
      check(f, detail::checkDeviceValue(x.name, x.value));
      v.push_back(std::move(x));
    }
    std::sort(v.begin(), v.end(), [](const DeviceValue& a, const DeviceValue& b) { return a.name < b.name; });
    for (size_t i = 1; i < v.size(); ++i)
      if (v[i - 1].name == v[i].name) r_.failHere(PathSeg(&at, v[i].name), "duplicate key");
    return v;
  }

  Mixer mixer(const PathSeg& at) {
    static constexpr std::string_view K[] = {"volumeDb", "pan",     "mute",    "solo",   "arm",         "sends",
                                             "output",   "panMode", "monitor", "audioIn", "midiIn", "trackDelayMs"};
    Mixer mx;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case 0:
          mx.volumeDb = r_.readFloat(f);
          check(f, detail::checkVolume(mx.volumeDb));
          break;
        case 1:
          mx.pan = r_.readFloat(f);
          check(f, detail::checkParamValue(ParamKind::TrackPan, mx.pan));
          break;
        case 2: mx.mute = r_.readBool(f); break;
        case 3: mx.solo = r_.readBool(f); break;
        case 4: mx.arm = r_.readBool(f); break;
        case 5: mx.sends = sends(f); break;
        case 6: mx.output = output(f); break;
        case 7: {  // TX.pan-laws (schema 18)
          std::string key;
          r_.readString(f, key);
          const std::optional<PanMode> pm = panModeFromKey(key);
          if (!pm) r_.failHere(f, "unknown pan law \"" + key + "\"", ErrorCode::InvalidArgument);
          mx.panMode = *pm;
          break;
        }
        case 8: mx.monitor = static_cast<MonitorMode>(name(f, kMonitorNames, "monitor mode")); break;  // T6.1
        case 9: {
          static constexpr std::string_view A[] = {"first", "channels"};
          Members am(r_, f, A);
          for (int q; (q = am.next()) >= 0;) {
            const PathSeg g(&f, A[static_cast<size_t>(q)]);
            const int64_t v = r_.readInt(g);
            if (q == 0) {
              if (v < 0 || v >= kMaxInputChannels) r_.failValue(g, "input channel out of range");
              mx.audioIn.firstChannel = static_cast<uint16_t>(v);
            } else {
              if (v < 1 || v > 2) r_.failValue(g, "an audio input has 1 or 2 channels");
              mx.audioIn.channels = static_cast<uint8_t>(v);
            }
          }
          am.require({0, 1});
          break;
        }
        case 10: {
          static constexpr std::string_view I[] = {"kind", "port", "channel"};
          Members im(r_, f, I);
          for (int q; (q = im.next()) >= 0;) {
            const PathSeg g(&f, I[static_cast<size_t>(q)]);
            if (q == 0) mx.midiIn.kind = static_cast<MidiInputKind>(name(g, kMidiInputNames, "MIDI input"));
            if (q == 1) mx.midiIn.port = str(g);
            if (q == 2) {
              const int64_t v = r_.readInt(g);
              if (v < 0 || v > 16) r_.failValue(g, "MIDI channel out of range (0 = all, 1 … 16)");
              mx.midiIn.channel = static_cast<uint8_t>(v);
            }
          }
          im.require({0, 2});
          break;
        }
        case 11: mx.trackDelayMs = r_.readFloat(f); break;
      }
    }
    m.require({0, 1, 2, 3, 4, 5, 6});
    return mx;
  }

  // ---- T6.1 (schema 22) ----
  NoteInput noteInput(const PathSeg& at) {
    static constexpr std::string_view K[] = {"mode", "keyMap"};
    NoteInput n;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 0) n.mode = static_cast<NoteInputMode>(name(f, kNoteInputModeNames, "note input mode"));
      else n.keyMap = static_cast<InputKeyMap>(name(f, kKeyMapNames, "key map"));
    }
    m.require({0, 1});
    return n;
  }

  std::vector<TakeLanePtr> takeLanes(const PathSeg& at) {
    std::vector<TakeLanePtr> v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      static constexpr std::string_view K[] = {"id", "name", "clips"};
      auto lane = std::make_shared<TakeLane>();
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) lane->id = LaneId{defineId(f)};
        if (k == 1) lane->name = str(f);
        if (k == 2) lane->clips = clips(f);
      }
      m.require({0, 1, 2});
      v.push_back(std::move(lane));
    }
    return v;
  }

  PunchRegion punch(const PathSeg& at) {
    static constexpr std::string_view K[] = {"in", "out", "enabled"};
    PunchRegion r;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 0) r.in = tick(f);
      if (k == 1) r.out = tick(f);
      if (k == 2) r.enabled = r_.readBool(f);
    }
    m.require({0, 1, 2});
    checkAt(at, m.start(), detail::checkPunch(r));
    return r;
  }

  RecordSettings record(const PathSeg& at) {
    static constexpr std::string_view K[] = {"countInBars", "metronome", "metronomeDb", "overdub", "recordQuantize",
                                             "metronomeCue", "automationArm"};
    RecordSettings r;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case 0: {
          const int64_t v = r_.readInt(f);
          if (v != 0 && v != 1 && v != 2 && v != 4) r_.failValue(f, "count-in is 0, 1, 2 or 4 bars");
          r.countInBars = static_cast<uint8_t>(v);
          break;
        }
        case 1: r.metronome = r_.readBool(f); break;
        case 2: r.metronomeDb = r_.readFloat(f); break;
        case 3: r.overdub = r_.readBool(f); break;
        case 4: r.recordQuantize = r_.readInt(f); break;
        case 5: r.metronomeCue = r_.readBool(f); break;
        case 6: r.automationArm = r_.readBool(f); break;
      }
    }
    m.require({0, 1, 2, 3, 4});
    checkAt(at, m.start(), detail::checkRecordSettings(r));
    return r;
  }

  ControlMappingList controlMappingList(const PathSeg& at) {  // VP.9 (checked against the project after the load)
    ControlMappingList v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      static constexpr std::string_view K[] = {"port", "channel", "source", "number", "kind",     "owner",
                                               "target", "param", "min",    "max",    "takeover", "encoding"};
      ControlMapping cm;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        switch (k) {
          case 0: cm.port = str(f); break;
          case 1: cm.channel = static_cast<uint8_t>(std::clamp<int64_t>(r_.readInt(f), 0, 255)); break;
          case 2: cm.source = static_cast<ControlSourceKind>(name(f, kControlSourceNames, "a control source")); break;
          case 3: cm.number = static_cast<uint8_t>(std::clamp<int64_t>(r_.readInt(f), 0, 255)); break;
          case 4: cm.target.kind = static_cast<ParamKind>(name(f, kParamKindNames, "parameter kind")); break;
          case 5: cm.target.owner = static_cast<uint32_t>(r_.readInt(f)); break;
          case 6: cm.target.target = static_cast<uint32_t>(r_.readInt(f)); break;
          case 7: cm.param = str(f); break;
          case 8: cm.min = r_.readDouble(f); break;
          case 9: cm.max = r_.readDouble(f); break;
          case 10: cm.takeover = static_cast<ControlTakeover>(name(f, kTakeoverNames, "a takeover mode")); break;
          case 11: cm.encoding = static_cast<ControlEncoding>(name(f, kEncodingNames, "an encoding")); break;
        }
      }
      m.require({1, 2, 3, 4, 5, 8, 9, 10});
      if (cm.target.kind == ParamKind::DeviceParam) cm.target = ParamRef::device(DeviceId{cm.target.owner}, cm.param);
      v.push_back(std::move(cm));
    }
    return v;
  }

  // [[sourceFrame, contentTick], …]
  std::vector<WarpMarker> warpMarkers(const PathSeg& at) {
    std::vector<WarpMarker> v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      WarpMarker w;
      r_.beginArray(el);
      if (!r_.nextElement(el)) r_.failHere(el, "a warp marker is [sourceFrame, contentTick]", ErrorCode::InvalidArgument);
      w.sourceFrame = r_.readDouble(el);
      if (!r_.nextElement(el)) r_.failHere(el, "a warp marker is [sourceFrame, contentTick]", ErrorCode::InvalidArgument);
      w.content = tick(el);
      if (r_.nextElement(el)) r_.failHere(el, "a warp marker is [sourceFrame, contentTick]", ErrorCode::InvalidArgument);
      v.push_back(w);
    }
    return v;
  }

  WarpParams warpParams(const PathSeg& at) {
    static constexpr std::string_view K[] = {"granulation", "beatsLoop", "beatsEnvelope", "grainSizeMs",
                                             "flux",        "formants",  "envelope"};
    WarpParams w;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case 0: w.beatsGranulation = r_.readInt(f); break;
        case 1: w.beatsLoop = static_cast<BeatsLoop>(name(f, kBeatsLoopNames, "Beats loop")); break;
        case 2: w.beatsEnvelope = r_.readFloat(f); break;
        case 3: w.grainSizeMs = r_.readFloat(f); break;
        case 4: w.flux = r_.readFloat(f); break;
        case 5: w.formants = r_.readFloat(f); break;
        case 6: w.envelope = r_.readFloat(f); break;
      }
    }
    m.require({0, 1, 2, 3, 4, 5, 6});
    return w;
  }

  std::vector<Send> sends(const PathSeg& at) {
    std::vector<Send> v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      static constexpr std::string_view K[] = {"target", "levelDb", "preFader"};
      Send s;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) s.target = TrackId{ref(f)};
        if (k == 1) {
          s.levelDb = r_.readFloat(f);
          check(f, detail::checkVolume(s.levelDb));
        }
        if (k == 2) s.preFader = r_.readBool(f);
      }
      m.require({0, 1, 2});
      if (s.levelDb == kMinVolumeDb && !s.preFader)
        json::fail(el, "a send at the default (-70 dB, post-fader) is implicit and must not be stored",
                   ErrorCode::InvalidArgument, m.start());
      if (!v.empty() && v.back().target >= s.target)
        json::fail(el, "sends must be sorted by target id, one per target", ErrorCode::InvalidArgument, m.start());
      v.push_back(s);
    }
    return v;
  }

  Output output(const PathSeg& at) {
    if (r_.peek() == Reader::Kind::String) {
      const std::string s = str(at);
      if (s == "default") return Output{OutputKind::Default, {}};
      if (s == "master") return Output{OutputKind::Master, {}};
      if (s == "none") return Output{OutputKind::None, {}};
      r_.failValue(at, "output must be \"default\", \"master\", \"none\" or {\"track\": id}");
    }
    static constexpr std::string_view K[] = {"track"};
    Output o{OutputKind::Track, {}};
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) o.track = TrackId{ref(PathSeg(&at, "track"))};
    m.require({0});
    return o;
  }

  std::vector<LanePtr> lanes(const PathSeg& at) {
    std::vector<LanePtr> v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      static constexpr std::string_view K[] = {"id", "param", "points"};
      auto l = std::make_shared<AutomationLane>();
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) l->id = LaneId{defineId(f)};
        if (k == 1) l->param = param(f, l->paramName);
        if (k == 2) l->points = points(f, l->param, m.has(1));
      }
      m.require({0, 1, 2});
      v.push_back(std::move(l));
    }
    return v;
  }

  // T4.18: "name" for a deviceParam (the param's name; target = its hash) and a chainMixer ("volume" / "pan").
  ParamRef param(const PathSeg& at, std::string& paramName) {
    static constexpr std::string_view K[] = {"kind", "owner", "target", "name"};
    ParamRef r;
    Members m(r_, at, K);
    size_t targetPos = 0, namePos = 0;
    std::string text;
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 0) r.kind = static_cast<ParamKind>(name(f, kParamKindNames, "parameter kind"));
      if (k == 1) r.owner = ref(f);
      if (k == 2) {
        r.target = ref(f);
        targetPos = r_.valueStart();
      }
      if (k == 3) {
        text = str(f);
        namePos = r_.valueStart();
      }
    }
    m.require({0, 1});
    if (r.kind == ParamKind::TrackSend) m.require({2});
    else if (m.has(2) && !isGrooveParamKind(r.kind))  // GL.7: a groove control's target is its layer
      json::fail(PathSeg(&at, "target"), "only sends have a target", ErrorCode::InvalidArgument, targetPos);
    if (r.kind == ParamKind::DeviceParam) {
      m.require({3});
      r.target = deviceParamHash(text);
      paramName = std::move(text);
    } else if (m.has(3)) {
      json::fail(PathSeg(&at, "name"), "only device parameters have a name", ErrorCode::InvalidArgument, namePos);
    }
    return r;
  }

  // Breakpoints are validated against the lane's parameter range, so "param" must come before "points".
  std::vector<Breakpoint> points(const PathSeg& at, const ParamRef& param, bool haveParam) {
    if (!haveParam) r_.failHere(at, "\"param\" must come before \"points\"", ErrorCode::InvalidArgument);
    const ParamRange range = paramRange(param);
    std::vector<Breakpoint> v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      static constexpr std::string_view K[] = {"id", "tick", "value", "curve"};
      Breakpoint b;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) b.id = BreakpointId{defineId(f)};
        if (k == 1) b.tick = tick(f);
        if (k == 2) {
          b.value = r_.readFloat(f);
          if (!detail::finiteIn(b.value, range.min, range.max)) r_.failValue(f, "value out of the parameter's range");
        }
        if (k == 3) {
          b.curve = r_.readFloat(f);
          if (!detail::finiteIn(b.curve, -1.0, 1.0)) r_.failValue(f, "curve must be in [-1, 1]");
        }
      }
      m.require({0, 1, 2, 3});
      if (!v.empty() && !detail::pointLess(v.back(), b))
        json::fail(el, "breakpoints must be sorted by (tick, id)", ErrorCode::InvalidArgument, m.start());
      v.push_back(b);
    }
    return v;
  }

  // ---- Clips and notes ----
  std::vector<ClipSlot> clips(const PathSeg& at) {
    std::vector<ClipSlot> v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      const size_t start = r_.pos();
      ClipSlot c = clip(el);
      if (!v.empty() && std::pair(v.back().start(), v.back().id) >= std::pair(c.start(), c.id))
        json::fail(el, "clips must be sorted by (start, id)", ErrorCode::InvalidArgument, start);
      v.push_back(std::move(c));
    }
    return v;
  }

  // A note clip, or (T5.3) an audio clip tagged "kind": "audio": one key list for both (a pull reader meets the tag
  // wherever it is), each kind requiring its own keys and refusing the other's.
  ClipSlot clip(const PathSeg& at) {
    static constexpr std::string_view K[] = {
        "id",     "name",    "colour", "start",  "length",  "contentStart", "loop",   "signature", "tuning",
        "active", "notes",   "fundamental",
        "kind",   "sample",  "warp",   "contentStartFrame", "seconds", "sourceBpm", "gainDb", "transpose",
        "detuneCents", "reverse", "fadeIn", "fadeOut", "crossfadeIn", "markers", "warpParams", "take", "noEdgeFade",
        "groups", "written", "curves", "mode", "converted", "heldGroove", "playedTime"};
    enum { kKind = 12, kSample, kWarp, kFrame, kSeconds, kBpm, kGain, kTranspose, kDetune, kReverse, kFadeIn, kFadeOut, kXfade,
           kMarkers, kWarpParams, kTake, kNoEdgeFade, kGroups, kWritten, kCurves, kMode, kConverted, kHeldGroove, kPlayedTime };
    size_t jiStart = 0;
    LaneId take;  // T6.1: the slot's provenance (either kind)
    NoteClip note;  // the fields both kinds have are read into it (T5.x-perf-audio: on the stack, not the heap)
    NoteClip* c = &note;
    AudioClip a;
    bool audio = false;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case kKind: {
          const std::string kind = str(f);
          if (kind != "audio") r_.failValue(f, "clip kind must be \"audio\" (note clips have no kind)");
          audio = true;
          break;
        }
        case kSample: a.sample = SampleId{ref(f)}; break;
        case kWarp: a.warp = static_cast<AudioWarp>(name(f, kWarpNames, "warp mode")); break;
        case kFrame: a.contentStartFrame = r_.readDouble(f); break;
        case kSeconds: a.seconds = r_.readDouble(f); break;
        case kBpm: a.sourceBpm = r_.readDouble(f); break;
        case kGain: a.gainDb = r_.readFloat(f); break;
        case kTranspose: a.transpose = transpose(f); break;
        case kDetune: a.detuneCents = r_.readFloat(f); break;
        case kReverse: a.reverse = r_.readBool(f); break;
        case kFadeIn: a.fadeIn = fade(f); break;
        case kFadeOut: a.fadeOut = fade(f); break;
        case kXfade: a.crossfadeIn = r_.readInt(f); break;
        case kMarkers: a.markers = warpMarkers(f); break;       // T6.1
        case kWarpParams: a.warpParams = warpParams(f); break;  // T6.1
        case kTake: take = LaneId{ref(f)}; break;               // T6.1
        case kNoEdgeFade: a.noEdgeFade = r_.readBool(f); break;  // FZ.x-fix
        case kHeldGroove: a.playedTime = r_.readBool(f); break;  // BR22.M
        case kPlayedTime: (void)r_.readBool(f); break;  // BR25.C: BR22.M wrote it on every take and render, groove or not: it says nothing
        case kGroups: {  // T7.13
          jiStart = r_.pos();
          JiGroupList list = jiGroups(f);
          checkAt(f, jiStart, detail::checkJiGroups(list));
          c->groups = list.empty() ? nullptr : std::make_shared<const JiGroupList>(std::move(list));
          break;
        }
        case kWritten: {  // T7.13
          const size_t start = r_.pos();
          NoteWrittenList list = notesWritten(f);
          checkAt(f, start, detail::checkNotesWritten(list));
          c->written = list.empty() ? nullptr : std::make_shared<const NoteWrittenList>(std::move(list));
          break;
        }
        case kMode: c->mode = static_cast<NoteClipMode>(name(f, kClipModeNames, "clip mode")); break;  // VP.1
        case kConverted: {  // VP.1
          const size_t start = r_.pos();
          NoteConvertedList list = notesConverted(f);
          checkAt(f, start, detail::checkNotesConverted(list));
          c->converted = list.empty() ? nullptr : std::make_shared<const NoteConvertedList>(std::move(list));
          break;
        }
        case kCurves: {
          const size_t start = r_.pos();
          NoteCurveList list = noteCurves(f);
          checkAt(f, start, detail::checkNoteCurves(list));
          c->curves = list.empty() ? nullptr : std::make_shared<const NoteCurveList>(std::move(list));
          break;
        }
        case 0: c->id = ClipId{defineId(f)}; break;
        case 1: c->name = str(f); break;
        case 2: c->colour = colour(f); break;
        case 3: c->start = tick(f); break;
        case 4: c->length = length(f); break;
        case 5: c->contentStart = tick(f); break;
        case 6: {
          static constexpr std::string_view L[] = {"enabled", "start", "end"};
          Members lm(r_, f, L);
          for (int q; (q = lm.next()) >= 0;) {
            const PathSeg g(&f, L[static_cast<size_t>(q)]);
            if (q == 0) c->loop.enabled = r_.readBool(g);
            if (q == 1) c->loop.start = tick(g);
            if (q == 2) c->loop.end = tick(g);
          }
          lm.require({0, 1, 2});
          checkAt(f, lm.start(), detail::checkLoop(c->loop));
          break;
        }
        case 7: {
          static constexpr std::string_view S[] = {"numerator", "denominator"};
          Members sm(r_, f, S);
          for (int q; (q = sm.next()) >= 0;) {
            const PathSeg g(&f, S[static_cast<size_t>(q)]);
            if (q == 0) c->signature.numerator = i32(g);
            if (q == 1) c->signature.denominator = i32(g);
          }
          sm.require({0, 1});
          checkAt(f, sm.start(), detail::checkSignature(c->signature));
          break;
        }
        case 8: c->tuning = assignment(f); break;
        case 9: c->active = r_.readBool(f); break;
        case 10: c->notes = notes(f); break;
        case 11: {
          const size_t fstart = r_.pos();
          c->fundamental = fundamental(f);
          checkAt(f, fstart, detail::checkFundamental(c->fundamental));
          break;
        }
      }
    }
    if (!audio) {
      for (int k = kSample; k <= kNoEdgeFade; ++k)
        if (k != kTake && m.has(k)) json::fail(PathSeg(&at, K[static_cast<size_t>(k)]), "only audio clips have this key");
      m.require({0, 1, 2, 3, 4, 5, 6, 7, 9, 10});  // (AQ.4: no "tuning": it inherits)
      // T7.13: the groups and written identities against the notes (keys come in any order, so after the whole clip).
      checkAt(m.has(kGroups) ? PathSeg(&at, "groups") : PathSeg(&at, "notes"), m.has(kGroups) ? jiStart : m.start(),
              detail::checkClipJi(note));
      const ClipId id = note.id;
      return ClipSlot{id, std::make_shared<const NoteClip>(std::move(note)), nullptr, take};
    }
    for (int k : {7, 10, 11, static_cast<int>(kGroups), static_cast<int>(kWritten), static_cast<int>(kCurves),
                  static_cast<int>(kMode), static_cast<int>(kConverted)})
      if (m.has(k)) json::fail(PathSeg(&at, K[static_cast<size_t>(k)]), "only note clips have this key");
    m.require({0, 1, 2, 3, 4, kKind, kSample, kWarp, kSeconds});  // (OPT H7: the others are a new clip's when absent)
    a.id = c->id;
    a.name = std::move(c->name);
    a.colour = c->colour;
    a.start = c->start;
    a.length = c->length;
    a.contentStart = c->contentStart;
    a.loop = c->loop;
    a.tuning = c->tuning;
    a.active = c->active;
    const ClipId id = a.id;
    return ClipSlot{id, nullptr, std::make_shared<const AudioClip>(std::move(a)), take};
  }

  // T5.3: {"cents": x} | {"steps": n} | {"ratio": "n/d"} (exactly one).
  AudioTranspose transpose(const PathSeg& at) {
    static constexpr std::string_view K[] = {"cents", "steps", "ratio"};
    AudioTranspose t;
    int count = 0;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      ++count;
      if (k == 0) {
        t.unit = TransposeUnit::Cents;
        t.cents = r_.readDouble(f);
      } else if (k == 1) {
        t.unit = TransposeUnit::Steps;
        t.steps = i32(f);
      } else {
        std::string s;
        r_.readString(f, s);
        const std::optional<tuning::Rational> q = parseRatioText(s);
        if (!q || !q->isPositive()) r_.failValue(f, "ratio must be a positive \"n/d\"");
        t.unit = TransposeUnit::Ratio;
        t.ratio = *q;
      }
    }
    if (count != 1) json::fail(at, "a transpose has exactly one of \"cents\", \"steps\", \"ratio\"");
    return t;
  }

  // T5.3: {"length": ticks, "curve": number}.
  AudioFade fade(const PathSeg& at) {
    static constexpr std::string_view K[] = {"length", "curve"};
    AudioFade fd;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 0) fd.length = r_.readInt(f);
      else fd.curve = r_.readFloat(f);
    }
    m.require({0, 1});
    return fd;
  }

  // T3.6-fix1: {"steps": [{"note": id, "denominator": D, "ratio": "n/d"}]}.
  ClipFundamental fundamental(const PathSeg& at) {
    static constexpr std::string_view K[] = {"steps"};
    ClipFundamental out;
    auto ratioOf = [&](const PathSeg& f) {
      std::string s;
      r_.readString(f, s);
      const auto r = parseRatioText(s);
      if (!r || !r->isPositive()) r_.failValue(f, "ratio must be \"n/d\" with positive integers n, d");
      return r.value_or(tuning::Rational(1));
    };
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 0) {
        r_.beginArray(f);
        for (size_t i = 0; r_.nextElement(f); ++i) {
          const PathSeg el(&f, i);
          static constexpr std::string_view S[] = {"note", "denominator", "ratio"};
          HarmonicStep h;
          Members sm(r_, el, S);
          for (int q; (q = sm.next()) >= 0;) {
            const PathSeg g(&el, S[static_cast<size_t>(q)]);
            if (q == 0) h.note = NoteId{u32(g)};
            if (q == 1) h.denominator = r_.readInt(g);
            if (q == 2) h.ratio = ratioOf(g);
          }
          sm.require({0, 1, 2});
          out.steps.push_back(h);
        }
      }
    }
    return out;
  }

  // ---- T7.13: JI groups, written identities and note curves ----
  // [{"tick": t, "value": cents, "curve": c}], curve optional (0).
  std::vector<Breakpoint> curvePoints(const PathSeg& at) {
    static constexpr std::string_view K[] = {"tick", "value", "curve"};
    std::vector<Breakpoint> v;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      Breakpoint b;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) b.tick = r_.readInt(f);
        if (k == 1) b.value = r_.readFloat(f);
        if (k == 2) b.curve = r_.readFloat(f);
      }
      m.require({0, 1});
      v.push_back(b);
    }
    return v;
  }
  // "handles": [x1, y1, x2, y2] of a glide shape.
  void shapeHandles(const PathSeg& f, GlideShape& shape) {
    float h[4] = {};
    size_t n = 0;
    r_.beginArray(f);
    for (; r_.nextElement(f); ++n) {
      const float x = r_.readFloat(PathSeg(&f, n));
      if (n < 4) h[n] = x;
    }
    if (n != 4) json::fail(f, "handles are [x1, y1, x2, y2]");
    shape.x1 = h[0];
    shape.y1 = h[1];
    shape.x2 = h[2];
    shape.y2 = h[3];
  }
  // [{"id": id, "anchor": note id, "index": N, "tuned": bool, "warps": [{"at": t, "glide": t, "shape": "linear" | "s" |
  // "bezier", "handles": [x1, y1, x2, y2], "toJi": bool}]}]; tuned (default true), warps and handles optional.
  JiGroupList jiGroups(const PathSeg& at) {
    static constexpr std::string_view K[] = {"id", "anchor", "index", "warps", "tuned"};
    static constexpr std::string_view W[] = {"at", "glide", "shape", "handles", "toJi"};
    JiGroupList list;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      JiGroup g;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) g.id = JiGroupId{defineId(f)};
        if (k == 1) g.anchor = NoteId{ref(f)};
        if (k == 2) g.index = u32(f);
        if (k == 4) g.tuned = r_.readBool(f);
        if (k == 3) {
          r_.beginArray(f);
          for (size_t q = 0; r_.nextElement(f); ++q) {
            const PathSeg we(&f, q);
            JiWarp w;
            Members wm(r_, we, W);
            for (int j; (j = wm.next()) >= 0;) {
              const PathSeg wf(&we, W[static_cast<size_t>(j)]);
              if (j == 0) w.at = r_.readInt(wf);
              if (j == 1) w.glide = r_.readInt(wf);
              if (j == 2) w.shape.kind = static_cast<GlideShape::Kind>(name(wf, kGlideShapeNames, "shape"));
              if (j == 3) shapeHandles(wf, w.shape);
              if (j == 4) w.toJi = r_.readBool(wf);
            }
            wm.require({0, 1, 2, 4});
            g.warps.push_back(w);
          }
        }
      }
      m.require({0, 1, 2});
      list.push_back(std::move(g));
    }
    return list;
  }
  // VP.1: [{"note": id, "original": {pitch}, "key": {pitch}}].
  NoteConvertedList notesConverted(const PathSeg& at) {
    static constexpr std::string_view K[] = {"note", "original", "key"};
    NoteConvertedList list;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      NoteConverted w;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) w.note = NoteId{ref(f)};
        if (k == 1) w.original = pitch(f);
        if (k == 2) w.asKey = pitch(f);
      }
      m.require({0, 1, 2});
      list.push_back(w);
    }
    return list;
  }
  // [{"note": id, "pitch": {pitch}}].
  NoteWrittenList notesWritten(const PathSeg& at) {
    static constexpr std::string_view K[] = {"note", "pitch"};
    NoteWrittenList list;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      NoteWritten w;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) w.note = NoteId{ref(f)};
        if (k == 1) w.written = pitch(f);
      }
      m.require({0, 1});
      list.push_back(w);
    }
    return list;
  }
  // [{"note": id, "pitch": [points], "in": bend, "out": bend, "vibrato": vibrato, "pressure": [points], "timbre":
  // [points]}]; pitch, the bends (T7.11a), the vibrato (T7.14), pressure and timbre (VP.10b) optional.
  NoteCurveList noteCurves(const PathSeg& at) {
    static constexpr std::string_view K[] = {"note", "pitch", "in", "out", "vibrato", "pressure", "timbre"};
    NoteCurveList list;
    r_.beginArray(at);
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      NoteCurves nc;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        if (k == 0) nc.note = NoteId{ref(f)};
        if (k == 1) nc.pitch = curvePoints(f);
        if (k == 2) nc.bendIn = noteBend(f);
        if (k == 3) nc.bendOut = noteBend(f);
        if (k == 4) nc.vibrato = noteVibrato(f);
        if (k == 5) nc.pressure = curvePoints(f);
        if (k == 6) nc.timbre = curvePoints(f);
      }
      m.require({0});
      list.push_back(std::move(nc));
    }
    return list;
  }
  // {"depth": cents, "rate": r, "unit": "hz" | "beats", "onset": t, "fadeIn": t, "end": t, "fadeOut": t}.
  NoteVibrato noteVibrato(const PathSeg& at) {
    static constexpr std::string_view K[] = {"depth", "rate", "unit", "onset", "fadeIn", "end", "fadeOut"};
    NoteVibrato v;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 0) v.depthCents = r_.readFloat(f);
      if (k == 1) v.rate = r_.readFloat(f);
      if (k == 2) v.unit = static_cast<NoteVibrato::RateUnit>(name(f, kVibratoUnitNames, "unit"));
      if (k == 3) v.onset = r_.readInt(f);
      if (k == 4) v.fadeIn = r_.readInt(f);
      if (k == 5) v.end = r_.readInt(f);
      if (k == 6) v.fadeOut = r_.readInt(f);
    }
    m.require({0, 1, 2, 3, 4, 5, 6});
    return v;
  }
  // {"other": note id, "length": t, "shape": "linear" | "s" | "bezier", "handles": [x1, y1, x2, y2]}, handles optional.
  NoteBend noteBend(const PathSeg& at) {
    static constexpr std::string_view K[] = {"other", "length", "shape", "handles"};
    NoteBend b;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      if (k == 0) b.other = NoteId{ref(f)};
      if (k == 1) b.length = r_.readInt(f);
      if (k == 2) b.shape.kind = static_cast<GlideShape::Kind>(name(f, kGlideShapeNames, "shape"));
      if (k == 3) shapeHandles(f, b.shape);
    }
    m.require({0, 1, 2});
    return b;
  }

  NoteSeq notes(const PathSeg& at) {
    std::vector<Note> v;
    r_.beginArray(at);
    const size_t start = r_.valueStart();
    for (size_t i = 0; r_.nextElement(at); ++i) {
      const PathSeg el(&at, i);
      const size_t noteStart = r_.pos();
      const Note n = note(el);
      if (Status s = validateNote(n); !s) json::fail(el, s.error().message, ErrorCode::InvalidArgument, noteStart);
      ids_.push_back(n.id.value);
      v.push_back(n);
    }
    Result<NoteSeq> seq = NoteSeq::fromNotes(std::move(v));
    if (!seq) json::fail(at, seq.error().message, ErrorCode::InvalidArgument, start);
    return std::move(seq).value();
  }

  Note note(const PathSeg& at) {
    static constexpr std::string_view K[] = {"id",       "start",           "length", "pitch",        "velocity",
                                             "releaseVelocity", "chance", "velocityRange", "disabled"};
    Note n;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case 0: n.id = NoteId{ref(f)}; break;  // collected by notes() after validation
        case 1: n.start = r_.readInt(f); break;
        case 2: n.length = r_.readInt(f); break;
        case 3: n.pitch = pitch(f); break;
        case 4: n.velocity = r_.readFloat(f); break;
        case 5: n.releaseVelocity = r_.readFloat(f); break;
        case 6: n.chance = r_.readFloat(f); break;
        case 7: n.velocityRange = r_.readFloat(f); break;
        case 8:
          if (r_.readBool(f)) n.flags |= kNoteDisabled;
          break;
      }
    }
    m.require({0, 1, 2, 3, 4});
    return n;
  }

  tuning::PitchId pitch(const PathSeg& at) {
    static constexpr std::string_view K[] = {"degree", "equave", "ratio", "anchor", "anchorId", "cents", "key", "offset"};
    enum { kDegree, kEquave, kRatio, kAnchor, kAnchorId, kCents, kKey, kOffset };
    int32_t key = 0;
    float offset = 0.0f;
    int32_t degree = 0, equave = 0;
    std::optional<tuning::Rational> ratio;
    int anchor = 0;
    uint32_t anchorId = 0;
    double cents = 0.0;
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg f(&at, K[static_cast<size_t>(k)]);
      switch (k) {
        case kDegree: degree = i32(f); break;
        case kEquave: equave = i32(f); break;
        case kRatio: {
          std::string s;
          r_.readString(f, s);
          ratio = parseRatioText(s);
          if (!ratio || !ratio->isPositive()) r_.failValue(f, "ratio must be \"n/d\" with positive integers n, d");
          break;
        }
        case kAnchor: anchor = name(f, kAnchorNames, "anchor"); break;
        case kAnchorId: anchorId = u32(f); break;
        case kCents: cents = r_.readDouble(f); break;
        case kKey: key = i32(f); break;            // VP.1
        case kOffset: offset = r_.readFloat(f); break;
      }
    }
    const int kinds = int(m.has(kDegree)) + int(m.has(kRatio)) + int(m.has(kCents)) + int(m.has(kKey));
    if (kinds != 1)
      json::fail(at, "a pitch needs exactly one of \"degree\", \"ratio\", \"cents\" and \"key\"",
                 ErrorCode::InvalidArgument, m.start());
    auto only = [&](int key, bool allowed, const char* owner) {
      if (m.has(key) && !allowed)
        json::fail(PathSeg(&at, K[static_cast<size_t>(key)]), std::string("only allowed with \"") + owner + "\"",
                   ErrorCode::InvalidArgument, m.start());
    };
    only(kEquave, m.has(kDegree), "degree");
    only(kAnchor, m.has(kRatio), "ratio");
    only(kAnchorId, m.has(kRatio), "ratio");
    only(kOffset, m.has(kKey), "key");
    if (m.has(kKey)) return tuning::PitchId::fromKey(key, offset);  // range: validateNote / checkNotesConverted
    if (m.has(kDegree)) return tuning::PitchId::fromDegree(degree, equave);
    if (m.has(kRatio)) return tuning::PitchId::fromRatio(*ratio, static_cast<tuning::AnchorKind>(anchor), anchorId);
    return tuning::PitchId::fromCents(cents);
  }

  // ---- Cross-references (after the whole project is read) ----
  void validate(const PathSeg& root, const Project& p) {
    std::set<ParamRef> automated;
    auto walk = [&](auto& self, const PathSeg& listAt, const std::vector<TrackPtr>& list) -> void {
      for (size_t i = 0; i < list.size(); ++i) {
        const PathSeg at(&listAt, i);
        validateTrack(at, p, *list[i], automated);
        if (!list[i]->children.empty()) self(self, PathSeg(&at, "children"), list[i]->children);
      }
    };
    walk(walk, PathSeg(&root, "tracks"), p.tracks);
    walk(walk, PathSeg(&root, "returns"), p.returns);
    validateTrack(PathSeg(&root, "master"), p, *p.master, automated);
    if (Status s = detail::checkRouting(p); !s) json::fail(root, s.error().message);
    const PathSeg wiresAt(&root, "wires");
    const WireList& wl = wiresOf(p);
    // AQ.4: every block and every pair of ends looked up once (it was a scan of the project's blocks and of the wires
    // before it per wire).
    std::unordered_map<uint32_t, DeviceLoc> devs;
    std::unordered_multimap<size_t, size_t> byEnds;
    if (!wl.empty())
      forEachTrack(p, [&](const Track& t, const Track*) {
        for (uint32_t i = 0; i < t.devices.size(); ++i) devs.emplace(t.devices[i]->id.value, DeviceLoc{&t, t.devices[i].get(), i});
      });
    const auto device = [&](DeviceId d) {
      const auto it = devs.find(d.value);
      return it != devs.end() ? it->second : DeviceLoc{};
    };
    const auto endsHash = [](const Wire& w) {
      size_t h = std::hash<std::string_view>{}(w.port) * 31 + std::hash<std::string_view>{}(w.param);
      for (const uint32_t v : {w.from.value, w.to.value, w.noteSource.value, w.mixer.value, w.recordInput.value, w.mixerOut.value})
        h = h * 1099511628211ull + v;
      return h;
    };
    byEnds.reserve(wl.size());
    for (size_t i = 0; i < wl.size(); ++i) {
      const PathSeg el(&wiresAt, i);
      if (wl[i].fromMixerOut()) {  // RT.1
        if (findTrackPtr(p, wl[i].mixerOut) == nullptr) json::fail(PathSeg(&el, "mixerOut"), "no track with this id");
      } else if (wl[i].fromNoteSource()) {  // TMM.10-fix2
        const Track* t = findTrackPtr(p, wl[i].noteSource);
        if (t == nullptr) json::fail(PathSeg(&el, "notes"), "no track with this id");
        // TX.all-free: port "" is any track's own signal; the note outputs are a MIDI track's.
        if (!wl[i].port.empty() && t->kind != TrackKind::Midi)
          json::fail(PathSeg(&el, "notes"), "only a MIDI track has a note source");
      } else if (device(wl[i].from).track == nullptr) {
        json::fail(PathSeg(&el, "from"), "no device with this id");
      }
      if (wl[i].toRecordInput()) {  // RT.1
        if (findTrackPtr(p, wl[i].recordInput) == nullptr) json::fail(PathSeg(&el, "audioIn"), "no track with this id");
      } else if (wl[i].toMixer()) {  // TX.all-free
        if (findTrackPtr(p, wl[i].mixer) == nullptr) json::fail(PathSeg(&el, "mixer"), "no track with this id");
      } else if (device(wl[i].to).track == nullptr) {
        json::fail(PathSeg(&el, "to"), "no device with this id");
      }
      if (wl[i].chain)  // L7
        if (std::string e = detail::chainLinkProblem(wl[i], device(wl[i].from), device(wl[i].to)); !e.empty())
          json::fail(PathSeg(&el, "chain"), e);
      const size_t h = endsHash(wl[i]);
      for (auto [it, end] = byEnds.equal_range(h); it != end; ++it)
        if (wl[it->second].sameEnds(wl[i]))
          json::fail(el, "these two ports are already wired (wire " + std::to_string(wl[it->second].id.value) + ")");
      byEnds.emplace(h, i);
    }
    // RT.1 (audio_in.h): every Audio In on an audio track, one source, audio, no loop.
    if (Status s = detail::checkAudioIns(p); !s) json::fail(wiresAt, s.error().message);
    // VP.4b: no plugin inside an instrument group (it would run per voice).
    if (Status s = detail::checkPluginsOutsideVoices(p); !s) json::fail(wiresAt, s.error().message);

    std::sort(ids_.begin(), ids_.end());
    const auto dup = std::adjacent_find(ids_.begin(), ids_.end());
    if (dup != ids_.end()) duplicateId(root, p, *dup);
  }

  void validateTrack(const PathSeg& at, const Project& p, const Track& t, std::set<ParamRef>& automated) {
    if (Status s = detail::checkAssignment(p, t.tuning); !s) json::fail(PathSeg(&at, "tuning"), s.error().message);
    if (Status s = detail::checkGrooveAssignment(p, t.groove); !s) json::fail(PathSeg(&at, "groove"), s.error().message);
    const PathSeg mx(&at, "mixer");
    const PathSeg sends(&mx, "sends");
    for (size_t i = 0; i < t.mixer.sends.size(); ++i) {
      const Track* target = findTrackPtr(p, t.mixer.sends[i].target);
      if (!target || target->kind != TrackKind::Return || target->id == t.id) {
        const PathSeg el(&sends, i);
        json::fail(PathSeg(&el, "target"), "send target must be another return track");
      }
    }
    if (t.mixer.output.kind == OutputKind::Track) {
      const Track* g = findTrackPtr(p, t.mixer.output.track);
      if (!g || g->kind != TrackKind::Group || g->id == t.id)
        json::fail(PathSeg(&mx, "output"), "output target must be another group track");
    }
    const PathSeg lanes(&at, "lanes");
    for (size_t i = 0; i < t.lanes.size(); ++i) {
      const PathSeg la(&lanes, i);
      const AutomationLane& l = *t.lanes[i];
      if (Status s = detail::checkLaneParam(p, t, l.param, l.paramName); !s) json::fail(PathSeg(&la, "param"), s.error().message);
      if (!automated.insert(l.param).second)
        json::fail(PathSeg(&la, "param"), "this parameter already has an automation lane");
    }
    auto checkClips = [&](const PathSeg& clips, const std::vector<ClipSlot>& list) {
      for (size_t i = 0; i < list.size(); ++i) {
        const PathSeg cl(&clips, i);
        if (const AudioClip* a = list[i].audio.get()) {  // T5.3
          if (!findSample(p, a->sample))
            json::fail(PathSeg(&cl, "sample"), "unknown sample id " + std::to_string(a->sample.value));
          if (Status s = detail::checkAudioClip(p, *a); !s) json::fail(cl, s.error().message);
          continue;
        }
        if (Status s = detail::checkAssignment(p, list[i].clip->tuning); !s)
          json::fail(PathSeg(&cl, "tuning"), s.error().message);
      }
    };
    checkClips(PathSeg(&at, "clips"), t.clips);
    const PathSeg takes(&at, "takes");  // T6.1
    for (size_t i = 0; i < t.takes.size(); ++i) {
      const PathSeg el(&takes, i);
      checkClips(PathSeg(&el, "clips"), t.takes[i]->clips);
    }
  }

  [[noreturn]] void duplicateId(const PathSeg& root, const Project& p, uint32_t id) {
    // Find where it is used (file order of the containers); notes are reported by their clip.
    std::vector<std::string> where;
    auto see = [&](uint32_t v, const PathSeg& at) {
      if (v == id && where.size() < 2) where.push_back(json::renderPath(at));
    };
    const PathSeg tuns(&root, "tunings");
    for (size_t i = 0; i < p.tunings->size(); ++i) see((*p.tunings)[i]->id.value, PathSeg(&tuns, i));
    if (p.grooves) {
      const PathSeg grs(&root, "grooves");
      for (size_t i = 0; i < p.grooves->size(); ++i) see((*p.grooves)[i]->id.value, PathSeg(&grs, i));
    }
    const PathSeg locs(&root, "locators");
    for (size_t i = 0; i < p.locators->size(); ++i) see((*p.locators)[i].id.value, PathSeg(&locs, i));
    const PathSeg wiresAt(&root, "wires");
    for (size_t i = 0; i < wiresOf(p).size(); ++i) see(wiresOf(p)[i].id.value, PathSeg(&wiresAt, i));
    const PathSeg samplesAt(&root, "samples");
    for (size_t i = 0; i < samplesOf(p).size(); ++i) see(samplesOf(p)[i].id.value, PathSeg(&samplesAt, i));
    auto walkTrack = [&](auto& self, const PathSeg& at, const Track& t) -> void {
      see(t.id.value, at);
      const PathSeg devs(&at, "devices");
      for (size_t i = 0; i < t.devices.size(); ++i) see(t.devices[i]->id.value, PathSeg(&devs, i));
      const PathSeg lanes(&at, "lanes");
      for (size_t i = 0; i < t.lanes.size(); ++i) {
        const PathSeg la(&lanes, i);
        see(t.lanes[i]->id.value, la);
        const PathSeg pts(&la, "points");
        for (size_t j = 0; j < t.lanes[i]->points.size(); ++j) see(t.lanes[i]->points[j].id.value, PathSeg(&pts, j));
      }
      const PathSeg clips(&at, "clips");
      for (size_t i = 0; i < t.clips.size(); ++i) {
        const PathSeg cl(&clips, i);
        see(t.clips[i].id.value, cl);
        const PathSeg notes(&cl, "notes");
        if (t.clips[i].clip)
          for (const Note& n : t.clips[i].clip->notes) see(n.id.value, notes);
      }
      const PathSeg takes(&at, "takes");  // T6.1
      for (size_t i = 0; i < t.takes.size(); ++i) {
        const PathSeg tl(&takes, i);
        see(t.takes[i]->id.value, tl);
        const PathSeg tc(&tl, "clips");
        for (size_t j = 0; j < t.takes[i]->clips.size(); ++j) {
          const ClipSlot& c = t.takes[i]->clips[j];
          const PathSeg cl(&tc, j);
          see(c.id.value, cl);
          const PathSeg notes(&cl, "notes");
          if (c.clip)
            for (const Note& n : c.clip->notes) see(n.id.value, notes);
        }
      }
      const PathSeg kids(&at, "children");
      for (size_t i = 0; i < t.children.size(); ++i) self(self, PathSeg(&kids, i), *t.children[i]);
    };
    const PathSeg tracks(&root, "tracks");
    for (size_t i = 0; i < p.tracks.size(); ++i) walkTrack(walkTrack, PathSeg(&tracks, i), *p.tracks[i]);
    const PathSeg rets(&root, "returns");
    for (size_t i = 0; i < p.returns.size(); ++i) walkTrack(walkTrack, PathSeg(&rets, i), *p.returns[i]);
    walkTrack(walkTrack, PathSeg(&root, "master"), *p.master);
    std::string msg = "id " + std::to_string(id) + " is used by more than one entity";
    if (where.size() == 2) msg = where[1] + ": " + msg + " (also " + where[0] + ")";
    else if (!where.empty()) msg = where[0] + ": " + msg;
    throw json::JsonFail{ErrorCode::InvalidArgument, "", std::move(msg), std::string_view::npos, {}};
  }

  // ---- View state ----
  // Read during the main pass; ids are checked against the finished project afterwards.
  struct RawViewEntry {
    uint32_t id;
    bool flag;
    int32_t height;
    size_t pos;
  };
  struct RawNudge {
    uint32_t id;
    PatchNudge nudge;
    size_t pos;
  };
  struct RawWindow {
    uint32_t id;
    PanelWindowView win;
    size_t pos;
  };
  struct RawEditor {
    uint32_t id;
    PluginEditorView ed;
    size_t pos;
  };
  struct RawPlace {  // IS.7
    CircuitPlace place;
    size_t layout, set;  // set: kPlaceSetNames
    size_t i, pos;
  };
  struct RawView {
    std::vector<RawViewEntry> tracks, lanes;
    std::vector<RawNudge> nudges;  // T4.13 (optional "patch")
    std::vector<RawWindow> windows;  // GU.5 (optional "panels")
    std::vector<RawEditor> editors;  // VP.6 (optional "editors")
    std::vector<RawPlace> places;  // IS.7 (optional "circuit")
    std::array<std::array<uint32_t, 2>, kCircuitLayouts> numbers{};  // … each layout's: shuffles, arrangement
  };

  uint32_t circuitNumber(const PathSeg& at) {
    const int64_t n = r_.readInt(at);
    if (n < 0 || n > std::numeric_limits<uint32_t>::max()) r_.failValue(at, "a whole number, 0 to 4294967295");
    return static_cast<uint32_t>(n);
  }
  // IS.7: {layout: {"shuffles"?: n, "arrangement"?: n, "moved" | "homes": {part: [[id, x, y] | [id, x, y, band], …]}}}.
  // What an entry lacks or has wrong is said of the whole of it: without one of its numbers it would be another place (the
  // repair cuts what is named).
  void circuit(const PathSeg& at, RawView& view) {
    std::vector<RawPlace>& out = view.places;
    Members layouts(r_, at, kCircuitLayoutNames);
    for (int l; (l = layouts.next()) >= 0;) {
      const PathSeg inLayout(&at, kCircuitLayoutNames[static_cast<size_t>(l)]);
      static constexpr std::string_view kSets[] = {kPlaceSetNames[0], kPlaceSetNames[1], "shuffles", "arrangement"};
      Members sets(r_, inLayout, kSets);
      for (int s; (s = sets.next()) >= 0;) {
        const PathSeg inSet(&inLayout, kSets[s]);
        if (s >= 2) {
          view.numbers[static_cast<size_t>(l)][static_cast<size_t>(s - 2)] = circuitNumber(inSet);
          continue;
        }
        Members parts(r_, inSet, kPlacePartNames);
        for (int k; (k = parts.next()) >= 0;) {
          const PathSeg list(&inSet, kPlacePartNames[static_cast<size_t>(k)]);
          r_.beginArray(list);
          for (size_t i = 0; r_.nextElement(list); ++i) {
            const PathSeg el(&list, i);
            RawPlace e{{}, static_cast<size_t>(l), static_cast<size_t>(s), i, r_.pos()};
            int64_t n[4] = {0, 0, 0, 0};
            size_t count = 0;
            r_.beginArray(el);
            for (; r_.nextElement(el); ++count) {
              const int64_t v = r_.readInt(el);
              if (count < 4) n[count] = v;
            }
            constexpr int64_t kMost = static_cast<int64_t>(kMaxCircuitCoord);
            if (count < 3 || count > 4 || n[0] < 1 || n[0] > kMaxId || std::max(std::abs(n[1]), std::abs(n[2])) > kMost ||
                n[3] < std::numeric_limits<int32_t>::min() || n[3] > std::numeric_limits<int32_t>::max())
              json::fail(el, "a place is [id, x, y] or [id, x, y, band], x and y whole and within ±10000000", ErrorCode::InvalidArgument, e.pos);
            e.place.key = {static_cast<uint32_t>(n[0]), static_cast<PlacePart>(k)};
            e.place.x = static_cast<float>(n[1]), e.place.y = static_cast<float>(n[2]);
            e.place.band = static_cast<int32_t>(n[3]);
            out.push_back(e);
          }
        }
      }
    }
  }

  RawView view(const PathSeg& at) {
    RawView v;
    static constexpr std::string_view K[] = {"tracks", "lanes", "patch", "panels", "editors", "circuit"};
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg list(&at, K[static_cast<size_t>(k)]);
      if (k == 5) {
        circuit(list, v);
        continue;
      }
      if (k == 4) {  // VP.6: a plugin device's editor
        r_.beginArray(list);
        for (size_t i = 0; r_.nextElement(list); ++i) {
          const PathSeg el(&list, i);
          static constexpr std::string_view N[] = {"id", "mode", "x", "y"};
          RawEditor e{0, {}, r_.pos()};
          Members em(r_, el, N);
          bool xy[2] = {false, false};
          for (int q; (q = em.next()) >= 0;) {
            const PathSeg f(&el, N[static_cast<size_t>(q)]);
            if (q == 0) e.id = ref(f);
            if (q == 1) {
              std::string mode;
              r_.readString(f, mode);
              if (mode == "off") e.ed.mode = PluginEditorMode::Off;
              else if (mode == "window") e.ed.mode = PluginEditorMode::Window;
              else if (mode == "node") e.ed.mode = PluginEditorMode::Node;
              else r_.failValue(f, "an editor's mode is \"off\", \"window\" or \"node\"");
            }
            if (q >= 2) {
              const int64_t c = r_.readInt(f);
              if (c < -kMaxEditorWindowCoord || c > kMaxEditorWindowCoord) r_.failValue(f, "an editor window's place must be within ±100000");
              (q == 2 ? e.ed.x : e.ed.y) = static_cast<int32_t>(c);
              xy[q - 2] = true;
            }
          }
          em.require({0, 1});
          if (xy[0] != xy[1]) r_.failValue(el, "an editor window's place has both x and y");
          e.ed.placed = xy[0];
          v.editors.push_back(e);
        }
        continue;
      }
      if (k == 3) {  // GU.5: a group's panel window
        r_.beginArray(list);
        for (size_t i = 0; r_.nextElement(list); ++i) {
          const PathSeg el(&list, i);
          static constexpr std::string_view N[] = {"id", "open", "minimised", "edit", "x", "y", "w", "h", "folds"};
          RawWindow e{0, {}, r_.pos()};
          Members em(r_, el, N);
          for (int q; (q = em.next()) >= 0;) {
            const PathSeg f(&el, N[static_cast<size_t>(q)]);
            if (q == 8) {  // SM.9 (optional): [[fold element id, 0 | 1], …]
              r_.beginArray(f);
              for (size_t j = 0; r_.nextElement(f); ++j) {
                const PathSeg ef(&f, j);
                int64_t pair[2] = {0, 0};
                size_t count = 0;
                r_.beginArray(ef);
                for (size_t c = 0; r_.nextElement(ef); ++c) {
                  const int64_t x = r_.readInt(PathSeg(&ef, c));
                  if (count < 2) pair[count] = x;
                  ++count;
                }
                if (count != 2 || pair[0] < 1 || pair[0] > 0xFFFFFFFFll || (pair[1] != 0 && pair[1] != 1) || e.win.foldOpen(static_cast<uint32_t>(pair[0])))
                  r_.failValue(ef, "a fold is [element id ≥ 1, 0 | 1], one per element");
                e.win.setFoldOpen(static_cast<uint32_t>(pair[0]), pair[1] == 1);
              }
              continue;
            }
            if (q == 0) e.id = ref(f);
            if (q == 1) e.win.open = r_.readBool(f);
            if (q == 2) e.win.minimised = r_.readBool(f);
            if (q == 3) e.win.edit = r_.readBool(f);
            if (q >= 4) {
              const float d = r_.readFloat(f);
              if (!(std::fabs(d) <= kMaxPanelWindowCoord) || (q >= 6 && d < 0.0f))
                r_.failValue(f, "a panel window's place must be finite (within ±1e5; its size ≥ 0)");
              (q == 4 ? e.win.x : q == 5 ? e.win.y : q == 6 ? e.win.w : e.win.h) = d;
            }
          }
          em.require({0, 1, 4, 5, 6, 7});
          v.windows.push_back(e);
        }
        continue;
      }
      if (k == 2) {
        r_.beginArray(list);
        for (size_t i = 0; r_.nextElement(list); ++i) {
          const PathSeg el(&list, i);
          static constexpr std::string_view N[] = {"id", "dx", "dy", "scale", "pinIn", "pinOut", "mixerX", "mixerY", "laneH", "folded", "tuningOpen",
                                                   "tuningWheel", "in", "slot", "grooveOpen", "byHand"};
          RawNudge e{0, {}, r_.pos()};
          bool mixerSeen[2] = {false, false};
          Members em(r_, el, N);
          for (int q; (q = em.next()) >= 0;) {
            const PathSeg f(&el, N[static_cast<size_t>(q)]);
            if (q == 0) e.id = ref(f);
            if (q == 1) e.nudge.dx = r_.readFloat(f);
            if (q == 2) e.nudge.dy = r_.readFloat(f);
            if (q == 3) {  // TX.resize (optional)
              e.nudge.scale = r_.readFloat(f);
              if (!(e.nudge.scale >= kMinPatchScale && e.nudge.scale <= kMaxPatchScale))
                r_.failValue(f, "a block's scale must be within 0.05 … 3");
            }
            if (q == 4 || q == 5) {  // TX.orbit-ports (optional): degrees
              const float d = r_.readFloat(f);
              if (!(d >= -360.0f && d <= 360.0f)) r_.failValue(f, "a pinned port's angle must be within -360 … 360 degrees");
              (q == 4 ? e.nudge.inPinned : e.nudge.outPinned) = true;
              (q == 4 ? e.nudge.inAngle : e.nudge.outAngle) = patchPinRadians(d);
            }
            if (q == 6 || q == 7) {  // TX.mixer-look (optional, both or neither): a placed mixer, from its band's corner
              const float d = r_.readFloat(f);
              if (!(std::fabs(d) <= 1.0e6f)) r_.failValue(f, "a placed mixer's offset must be finite (within ±1e6)");
              (q == 6 ? e.nudge.mixerX : e.nudge.mixerY) = d;
              mixerSeen[q - 6] = true;
            }
            if (q == 8) {  // TL.1 (optional): a band's lane height
              e.nudge.laneH = r_.readFloat(f);
              if (!(e.nudge.laneH >= kMinPatchLaneH && e.nudge.laneH <= kMaxPatchLaneH))
                r_.failValue(f, "a lane's height must be within 16 … 1024");
            }
            if (q == 9) e.nudge.folded = r_.readBool(f);  // TL.1 (optional)
            if (q == 10) e.nudge.tuningOpen = r_.readBool(f);  // BR.tuning-block (optional)
            if (q == 11) e.nudge.tuningWheel = r_.readBool(f);  // BR.tuning-outside (optional)
            if (q == 12) e.nudge.placeIn = ref(f);  // BR.H (optional)
            if (q == 14) e.nudge.grooveOpen = r_.readBool(f);  // GL.2 (optional)
            if (q == 15) e.nudge.byHand = r_.readBool(f);  // IS.8c (optional)
            if (q == 13) {  // BR.H (optional): [pinTop, w, h]
              float slot[3] = {0.0f, 0.0f, 0.0f};
              size_t count = 0;
              r_.beginArray(f);
              for (size_t j = 0; r_.nextElement(f); ++j) {
                const PathSeg vf(&f, j);
                const float x = r_.readFloat(vf);
                if (count < 3) slot[count] = x;
                ++count;
              }
              if (count != 3 || !(slot[0] > 0.0f && slot[1] > 0.0f && slot[2] > 0.0f && slot[0] <= 1.0e6f && slot[1] <= 1.0e6f && slot[2] <= 1.0e6f))
                r_.failValue(f, "a group's slot is [pin row, width, height], each within 0 … 1e6");
              e.nudge.pinTop = slot[0], e.nudge.slotW = slot[1], e.nudge.slotH = slot[2];
            }
          }
          em.require({0, 1, 2});
          if (mixerSeen[0] != mixerSeen[1]) r_.failValue(el, "a placed mixer needs both mixerX and mixerY");
          e.nudge.mixerPlaced = mixerSeen[0];
          e.nudge.byHand = e.nudge.byHand && e.nudge.placeIn != 0;
          v.nudges.push_back(e);
        }
        continue;
      }
      std::vector<RawViewEntry>& out = k == 0 ? v.tracks : v.lanes;
      r_.beginArray(list);
      for (size_t i = 0; r_.nextElement(list); ++i) {
        const PathSeg el(&list, i);
        static constexpr std::string_view T[] = {"id", "folded", "height"};
        static constexpr std::string_view L[] = {"id", "visible", "height"};
        const std::span<const std::string_view> names = k == 0 ? std::span<const std::string_view>(T)
                                                               : std::span<const std::string_view>(L);
        RawViewEntry e{0, false, 0, r_.pos()};
        Members em(r_, el, names);
        for (int q; (q = em.next()) >= 0;) {
          const PathSeg f(&el, names[static_cast<size_t>(q)]);
          if (q == 0) e.id = ref(f);
          if (q == 1) e.flag = r_.readBool(f);
          if (q == 2) {
            e.height = i32(f);
            if (e.height < 0) r_.failValue(f, "height must be >= 0 (0 = the theme's default)");
          }
        }
        em.require({0, 1, 2});
        out.push_back(e);
      }
    }
    m.require({0, 1});
    return v;
  }

  ViewState resolveView(const PathSeg& at, const RawView& raw, const Project& p) {
    std::vector<uint32_t> trackIds, laneIds;
    forEachTrack(p, [&](const Track& t, const Track*) {
      trackIds.push_back(t.id.value);
      for (const LanePtr& l : t.lanes) laneIds.push_back(l->id.value);
    });
    std::sort(trackIds.begin(), trackIds.end());
    std::sort(laneIds.begin(), laneIds.end());
    ViewState v;
    for (int k = 0; k < 2; ++k) {
      const PathSeg list(&at, k == 0 ? "tracks" : "lanes");
      const std::vector<RawViewEntry>& entries = k == 0 ? raw.tracks : raw.lanes;
      const std::vector<uint32_t>& ids = k == 0 ? trackIds : laneIds;
      for (size_t i = 0; i < entries.size(); ++i) {
        const RawViewEntry& e = entries[i];
        const PathSeg el(&list, i);
        if (!std::binary_search(ids.begin(), ids.end(), e.id))
          json::fail(PathSeg(&el, "id"), k == 0 ? "no track has this id" : "no automation lane has this id",
                     ErrorCode::InvalidArgument, e.pos);
        const bool fresh = k == 0 ? v.tracks.emplace(TrackId{e.id}, TrackView{e.flag, e.height}).second
                                  : v.lanes.emplace(LaneId{e.id}, LaneView{e.flag, e.height}).second;
        if (!fresh) json::fail(el, "duplicate view entry for this id", ErrorCode::InvalidArgument, e.pos);
      }
    }
    if (!raw.nudges.empty()) {  // T4.13: by track or device id
      std::vector<uint32_t> entityIds = trackIds;
      forEachTrack(p, [&](const Track& t, const Track*) {
        for (const DevicePtr& d : t.devices) entityIds.push_back(d->id.value);
      });
      std::sort(entityIds.begin(), entityIds.end());
      const PathSeg list(&at, "patch");
      for (size_t i = 0; i < raw.nudges.size(); ++i) {
        const RawNudge& e = raw.nudges[i];
        const PathSeg el(&list, i);
        if (!std::binary_search(entityIds.begin(), entityIds.end(), e.id))
          json::fail(PathSeg(&el, "id"), "no track or device has this id", ErrorCode::InvalidArgument, e.pos);
        if (!std::isfinite(e.nudge.dx) || !std::isfinite(e.nudge.dy))
          json::fail(el, "a nudge must be finite", ErrorCode::InvalidArgument, e.pos);
        if (!v.patchNudges.emplace(e.id, e.nudge).second)
          json::fail(el, "duplicate view entry for this id", ErrorCode::InvalidArgument, e.pos);
      }
    }
    if (!raw.editors.empty()) {  // VP.6: by plugin device id
      std::vector<uint32_t> pluginIds;
      forEachTrack(p, [&](const Track& t, const Track*) {
        for (const DevicePtr& d : t.devices)
          if (d->plugin) pluginIds.push_back(d->id.value);
      });
      std::sort(pluginIds.begin(), pluginIds.end());
      const PathSeg list(&at, "editors");
      for (size_t i = 0; i < raw.editors.size(); ++i) {
        const RawEditor& e = raw.editors[i];
        const PathSeg el(&list, i);
        if (!std::binary_search(pluginIds.begin(), pluginIds.end(), e.id))
          json::fail(PathSeg(&el, "id"), "no plugin device has this id", ErrorCode::InvalidArgument, e.pos);
        if (!v.pluginEditors.emplace(e.id, e.ed).second)
          json::fail(el, "duplicate view entry for this id", ErrorCode::InvalidArgument, e.pos);
      }
    }
    if (!raw.windows.empty()) {  // GU.5: by device id (a group's window; SW.B1: any device face's folds, SM.9)
      std::vector<uint32_t> deviceIds;
      forEachTrack(p, [&](const Track& t, const Track*) {
        for (const DevicePtr& d : t.devices) deviceIds.push_back(d->id.value);
      });
      std::sort(deviceIds.begin(), deviceIds.end());
      const PathSeg list(&at, "panels");
      for (size_t i = 0; i < raw.windows.size(); ++i) {
        const RawWindow& e = raw.windows[i];
        const PathSeg el(&list, i);
        if (!std::binary_search(deviceIds.begin(), deviceIds.end(), e.id))
          json::fail(PathSeg(&el, "id"), "no device has this id", ErrorCode::InvalidArgument, e.pos);
        if (!v.panelWindows.emplace(e.id, e.win).second)
          json::fail(el, "duplicate view entry for this id", ErrorCode::InvalidArgument, e.pos);
      }
    }
    return v;
  }

  // IS.7: what each thing is in is not in the file (circuit_places.h: a place holds only where the thing is). Moved: the
  // project's; the homes: the view's.
  void resolveCircuit(const PathSeg& at, const RawView& raw, Project& p, ViewState& v) {
    CircuitPlaces sets[2];
    for (size_t l = 0; l < kCircuitLayouts; ++l) {
      sets[0].layouts[l].shuffles = sets[1].layouts[l].shuffles = raw.numbers[l][0];  // (only homes that hold are written)
      sets[1].layouts[l].arrangement = raw.numbers[l][1];
    }
    std::optional<PlaceIndex> index;
    const PathSeg circuitAt(&at, "circuit");
    for (const RawPlace& e : raw.places) {
      if (!index) index.emplace(p);
      const PathSeg inLayout(&circuitAt, kCircuitLayoutNames[e.layout]), inSet(&inLayout, kPlaceSetNames[e.set]);
      const PathSeg list(&inSet, kPlacePartNames[static_cast<size_t>(e.place.key.part)]), el(&list, e.i);
      LayoutPlaces& places = sets[e.set].layouts[e.layout];
      CircuitPlace c = e.place;
      c.parent = index->parentOf(c.key);
      if (c.parent == 0) json::fail(el, "nothing with this id has such a place in the circuit", ErrorCode::InvalidArgument, e.pos);
      if (places.find(c.key) != nullptr) json::fail(el, "a second place for this id", ErrorCode::InvalidArgument, e.pos);
      places.put(c);
    }
    if (!sets[0].empty()) p.circuitPlaces = std::make_shared<const CircuitPlaces>(std::move(sets[0]));
    if (std::any_of(raw.places.begin(), raw.places.end(), [](const RawPlace& e) { return e.set == 1; })) v.circuitHomes = std::make_shared<const CircuitPlaces>(std::move(sets[1]));
  }

  Reader r_;
  std::vector<uint32_t> ids_;
  CurveTable curves_;  // OPT H6
};

// ---- Errors ------------------------------------------------------------------------------------------------------

Error toError(const json::JsonFail& f, std::string_view text, std::string_view fileName, bool positionsValid) {
  Error e;
  e.code = f.code;
  e.message = f.path.empty() ? f.message : f.path + ": " + f.message;
  e.location.file = std::string(fileName);
  if (positionsValid && f.pos != std::string_view::npos && f.pos <= text.size()) {
    uint32_t line = 1, col = 1;
    for (size_t i = 0; i < f.pos; ++i) {
      if (text[i] == '\n') {
        ++line;
        col = 1;
      } else if ((static_cast<unsigned char>(text[i]) & 0xC0) != 0x80) {
        ++col;  // count code points, not UTF-8 continuation bytes
      }
    }
    e.location.line = line;
    e.location.col = col;
  }
  return e;
}

// schemaVersion: the first member in files we write; otherwise found by skipping the other members.
int64_t readSchemaVersion(std::string_view text) {
  Reader r(text);
  const PathSeg root;
  r.beginObject(root);
  std::string_view k;
  while (r.nextKey(root, k)) {
    if (k == "schemaVersion") return r.readInt(PathSeg(&root, "schemaVersion"));
    const std::string key(k);
    r.skipValue(PathSeg(&root, key));
  }
  json::fail(root, "missing key \"schemaVersion\"", ErrorCode::InvalidArgument, 0);
}

// ---- Repair (AQ.4; serialize.h LoadOptions::repairs) ----------------------------------------------------------------
// The strict reader names the item it refuses. The repair takes the smallest piece around it out of the file's text and
// reads the rest again, with the same strict reader, until the project loads: it knows no rule itself, and what it hands
// back passes them all. Pieces, smallest first: the member the failure names; a member of the item it is in whose
// absence clears it (a device's knob curves, a clip's fade); the item. Never a track, nor a whole list of items this
// build knows (one under a key it does not know holds nothing it could read: that goes).

// How much text one repair may read again in all (a 1 MB project: about 1000 reads, some seconds).
constexpr size_t kMaxRepairBytes = size_t{1} << 30;

bool within(const json::Path& p, std::span<const json::PathStep> outer) {
  return p.size() >= outer.size() && std::equal(outer.begin(), outer.end(), p.begin());
}
bool isTrack(const json::Path& item) {
  const std::string& list = item[item.size() - 2].key;
  return list == "children" || (item.size() == 2 && (list == "tracks" || list == "returns"));
}
// Records that only join other items: one without a part of it would join something else, so it goes as a whole, but for a
// member it reads well without (a cable's "chain").
bool joinsItems(const json::Path& item) {
  const std::string& list = item[item.size() - 2].key;
  return list == "wires" || list == "sends" || list == "controlMappings" || list == "lanes";
}
// ... and a cable does not without the name of an end: absent (OPT H7) it is the main port, another cable.
bool namesAnEnd(const json::Path& member) {
  return member.size() == 3 && member.front().key == "wires" && (member.back().key == "port" || member.back().key == "param");
}
bool isListOfItems(std::string_view text, const json::Path& member) {
  if (member.back().element) return false;
  const auto r = json::itemRange(text, member);
  if (!r) return false;
  const std::string_view v = text.substr(r->begin, r->end - r->begin);
  const size_t open = v.find_first_of("[{", v.find(':'));
  if (open == std::string_view::npos || v[open] != '[') return false;
  const size_t in = v.find_first_not_of(" \t\r\n", open + 1);
  return in != std::string_view::npos && v[in] == '{';
}
// What the user reads: "a cable's "chain" was left out ($.wires[3].chain: …)".
std::string leftOut(const json::Path& cut, const json::JsonFail& why) {
  static constexpr std::pair<std::string_view, std::string_view> kNames[] = {
      {"wires", "a cable"},   {"sends", "a send"},       {"controlMappings", "a MIDI mapping"}, {"lanes", "an automation lane"},
      {"devices", "a device"}, {"clips", "a clip"},      {"notes", "a note"},                   {"points", "a breakpoint"},
      {"samples", "a sample"}, {"tunings", "a tuning"},  {"grooves", "a groove"},               {"takes", "a take lane"},
      {"locators", "a locator"}, {"tracks", "a track"},  {"returns", "a return track"},         {"children", "a track"}};
  std::string what = cut.front().key == "view" ? "the saved view" : "the project";
  for (size_t i = cut.size(); i-- > 1 && cut.front().key != "view";)
    if (cut[i].element) {
      what = "an item";
      for (const auto& [list, name] : kNames)
        if (cut[i - 1].key == list) what = name;
      break;
    }
  if (!cut.back().element) what += "'s \"" + cut.back().key + "\"";
  return what + " was left out (" + why.path + ": " + why.message + ")";
}

// `text` (refused with `f`) read without the items it is refused for, each named in `notes`; nullopt: it cannot be.
std::optional<LoadedProject> readRepaired(std::string text, json::JsonFail f, std::vector<std::string>& notes) {
  size_t budget = kMaxRepairBytes;
  std::optional<LoadedProject> out;
  const auto refusal = [&](std::string_view t) -> std::optional<json::JsonFail> {  // none: `out` is the project
    budget -= std::min(budget, t.size());
    try {
      out = Decoder(t).project();
      return std::nullopt;
    } catch (json::JsonFail& e) {
      return std::move(e);
    }
  };
  const auto without = [&](const json::Path& cut) {
    std::string t;
    if (const auto r = json::itemRange(text, cut)) t.assign(text, 0, r->begin).append(text, r->end);
    return t;
  };
  while (budget > 0 && f.code != ErrorCode::Parse && !f.steps.empty()) {
    json::Path item = f.steps;
    while (!item.empty() && !item.back().element) item.pop_back();
    // `cut` goes when the rest is not refused for the same place any more.
    std::optional<json::JsonFail> next;
    const auto take = [&](const json::Path& cut, auto&& cleared) {
      if (budget == 0 || (isListOfItems(text, cut) && !(f.message == kUnknownKey && cut == f.steps))) return false;
      std::string t = without(cut);
      if (t.empty()) return false;
      next = refusal(t);
      if (next && !cleared(*next)) return false;
      text = std::move(t);
      notes.push_back(leftOut(cut, f));
      return true;
    };
    bool done = false;
    if (f.steps.size() > item.size() && !namesAnEnd(f.steps)) {  // the member it names; one the item cannot be without stays
      const std::span<const json::PathStep> owner(f.steps.data(), f.steps.size() - 1);
      done = take(f.steps, [&](const json::JsonFail& n) {
        if (!item.empty() && joinsItems(item)) return !within(n.steps, item);
        return !within(n.steps, f.steps) && !(n.steps.size() == owner.size() && within(n.steps, owner) && n.message.starts_with("missing key"));
      });
    }
    if (!done && !item.empty() && !joinsItems(item))
      for (const std::string& key : json::memberKeys(text, item)) {
        json::Path part = item;
        part.push_back({key, 0, false});
        if (key != "id" && (done = take(part, [&](const json::JsonFail& n) { return !within(n.steps, item); }))) break;
      }
    if (!done && !item.empty() && !isTrack(item)) done = take(item, [](const json::JsonFail&) { return true; });
    if (!done) return std::nullopt;
    if (!next) return out;
    f = std::move(*next);
  }
  return std::nullopt;
}

}  // namespace

// The tick resolution is part of the file format (no migrations: CLAUDE.md rule 6, AU.2).
static_assert(kPpq == 221760, "changing PPQ changes every stored tick");

Result<std::string> serializeProject(const Project& p, const ViewState& view) {
  std::string out;
  size_t notes = 0, audio = 0, blocks = 0, curves = 0, points = 0;
  forEachTrack(p, [&](const Track& t, const Track*) {
    blocks += t.devices.size();
    for (const DevicePtr& d : t.devices) curves += d->curves.size();
    for (const LanePtr& l : t.lanes) points += l->points.size();
    for (const ClipSlot& c : t.clips) {
      notes += c.clip ? c.clip->notes.size() : 0;
      audio += c.audio ? 1 : 0;
    }
  });
  // OPT H4: what each is in the text of two real songs (a block with its share of panels and meta state), a little over: the
  // text of 21 MB is written in place instead of growing, and copying itself, four or five times.
  out.reserve(4096 + notes * 124 + audio * 380 + blocks * 190 + curves * 150 + points * 76 + wiresOf(p).size() * 72);
  try {
    Encoder e(out);
    e.project(p, view);
  } catch (const json::JsonFail& f) {
    return Error{f.code, f.path + ": " + f.message, {}};
  } catch (const std::bad_alloc&) {
    return Error{ErrorCode::Unknown, "out of memory while saving the project", {}};
  }
  return out;
}

Result<LoadedProject> parseProject(std::string_view text, const LoadOptions& options) {
  if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
  try {
    // AU.2: only the current schema loads (no migrations: there are no user projects, CLAUDE.md rule 6).
    const int64_t version = readSchemaVersion(text);
    if (version != kSchemaVersion) {
      const std::string why = version > kSchemaVersion ? "the project was saved by a newer pqdaw" : "the project is too old";
      return Error{ErrorCode::Unsupported,
                   "$.schemaVersion: " + why + " (schema " + std::to_string(version) + "; this build reads " +
                       std::to_string(kSchemaVersion) + ")",
                   {std::string(options.fileName), 0, 0}};
    }
    LoadedProject out;
    try {
      out = Decoder(text).project();
    } catch (const json::JsonFail& f) {
      std::vector<std::string> notes;
      std::optional<LoadedProject> rest = options.repairs != nullptr ? readRepaired(std::string(text), f, notes) : std::nullopt;
      if (!rest) throw;
      *options.repairs = std::move(notes);
      out = std::move(*rest);
    }
    if (out.project) out.project = eqStripsRefreshed(out.project);   // EQ.7: EQs that show one band until they are opened
    return out;
  } catch (const json::JsonFail& f) {
    return toError(f, text, options.fileName, true);
  } catch (const std::bad_alloc&) {
    return Error{ErrorCode::Unknown, "out of memory while loading the project", {std::string(options.fileName), 0, 0}};
  }
}

}  // namespace pq::doc

// ==== T5.11: user-library files (library_files.h) ==================================================================

namespace pq::doc {

namespace {

template <class F>
Result<std::string> encodeLibrary(F&& f) {
  std::string out;
  try {
    Encoder e(out);
    f(e);
  } catch (const json::JsonFail& fail) {
    return Error{fail.code, fail.path + ": " + fail.message, {}};
  } catch (const std::bad_alloc&) {
    return Error{ErrorCode::Unknown, "out of memory while writing a library file", {}};
  }
  return out;
}

template <class T, class F>
Result<T> decodeLibrary(std::string_view text, std::string_view fileName, F&& f) {
  if (text.size() >= 3 && text.substr(0, 3) == "\xEF\xBB\xBF") text.remove_prefix(3);
  try {
    Decoder d(text);
    return f(d);
  } catch (const json::JsonFail& fail) {
    return toError(fail, text, fileName, true);
  } catch (const std::bad_alloc&) {
    return Error{ErrorCode::Unknown, "out of memory while reading a library file", {std::string(fileName), 0, 0}};
  }
}

// TU.3: a clip's named tuning as its definition (the file has no project tunings); the clip itself is written Inherit.
std::optional<TuningDef> portable(const TuningAssignment& a, const Project* p) {
  if (a.mode != TuningMode::Main) return std::nullopt;
  const TuningSlot* s = p ? findTuning(*p, a.main) : nullptr;
  return s ? std::optional<TuningDef>(s->def) : std::nullopt;
}

}  // namespace

Result<std::string> serializePreset(const Device& device, std::string_view name, std::span<const uint8_t> pluginState) {
  if (!pluginState.empty() && !isPluginDevice(device))
    return Error{ErrorCode::InvalidArgument, "$.pluginState: only a plugin device's preset holds a plugin state", {}};
  return encodeLibrary([&](Encoder& e) { e.presetFile(device, name, pluginState); });
}
Result<std::string> serializeGroupPreset(const BlockSet& blocks, std::string_view name, std::string_view item) {
  if (!oneThing(blocks.devices, item))
    return Error{ErrorCode::InvalidArgument, "$.devices: a group preset starts with its group", {}};
  return encodeLibrary([&](Encoder& e) { e.presetFile(blocks.devices, blocks.wires, name, {}, item); });
}
Result<PresetFile> parsePreset(std::string_view text, std::string_view fileName) {
  return decodeLibrary<PresetFile>(text, fileName, [](Decoder& d) { return d.presetFile(); });
}
Result<std::string> serializeTuning(const TuningFile& f) {
  return encodeLibrary([&](Encoder& e) { e.tuningFile(f); });
}
Result<TuningFile> parseTuning(std::string_view text, std::string_view fileName) {
  return decodeLibrary<TuningFile>(text, fileName, [](Decoder& d) { return d.tuningFile(); });
}
Result<std::string> serializeWavetable(const WavetableFile& f) {
  if (!f.table) return Error{ErrorCode::InvalidArgument, "$.table: no table", {}};
  if (std::string p = meta::wavetableDataProblem(*f.table); !p.empty()) return Error{ErrorCode::InvalidArgument, "$.table: " + p, {}};
  return encodeLibrary([&](Encoder& e) { e.wavetableFile(f); });
}
Result<WavetableFile> parseWavetable(std::string_view text, std::string_view fileName) {
  return decodeLibrary<WavetableFile>(text, fileName, [](Decoder& d) { return d.wavetableFile(); });
}
Result<std::string> serializeClip(const ClipFile& f, const Project* p) {
  ClipFile g = f;
  if (g.clip.audio) {
    if (!g.sample || g.sample->id != g.clip.audio->sample)
      return Error{ErrorCode::InvalidArgument, "$.samples: an audio clip needs its sample", {}};
    if (g.clip.audio->tuning.mode != TuningMode::Inherit) {
      AudioClip a = *g.clip.audio;
      g.tuning = portable(a.tuning, p);
      a.tuning = TuningAssignment::inherit();
      g.clip.audio = std::make_shared<const AudioClip>(std::move(a));
    }
  } else if (!g.clip.clip) {
    return Error{ErrorCode::InvalidArgument, "$.clip: no clip", {}};
  } else if (g.clip.clip->tuning.mode != TuningMode::Inherit) {
    NoteClip c = withNotes(*g.clip.clip, g.clip.clip->notes);
    g.tuning = portable(c.tuning, p);
    c.tuning = TuningAssignment::inherit();
    g.clip.clip = std::make_shared<const NoteClip>(std::move(c));
  }
  if (!g.clip.audio) g.sample.reset();
  return encodeLibrary([&](Encoder& e) { e.clipFile(g); });
}
Result<ClipFile> parseClip(std::string_view text, std::string_view fileName) {
  return decodeLibrary<ClipFile>(text, fileName, [](Decoder& d) { return d.clipFile(); });
}

}  // namespace pq::doc
