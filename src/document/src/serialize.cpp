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
#include <set>
#include <span>
#include <unordered_set>
#include <string>
#include <system_error>
#include <vector>

#include <nlohmann/json.hpp>

#include "checks.h"
#include "pq/document/audio_clip.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lanes.h"
#include "pq/document/library_files.h"
#include "pq/document/meta.h"
#include "knob_positions.h"
#include "json_io.h"
#include "pq/meta/data.h"
#include "pq/meta/registry.h"
#include "pq/meta/wavetable.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/modules.h"

namespace pq::doc {

namespace {

using json::PathSeg;
using json::Reader;
using json::Writer;

// ---- Names -------------------------------------------------------------------------------------------------------

constexpr std::array<std::string_view, 5> kTrackKindNames = {"midi", "group", "return", "master", "audio"};
constexpr std::array<std::string_view, 12> kParamKindNames = {
    "trackVolume", "trackPan", "trackMute", "trackSolo", "trackSend",
    "tuningReference", "tuningEquave", "mosGenerator", "mosPeriod", "mosStretch", "deviceParam", "wireAmount"};
constexpr std::array<std::string_view, 5> kWireReducerNames = {"sum", "last", "highest", "lowest", "loudest"};
constexpr std::array<std::string_view, 2> kWireLawNames = {"raw", "depth"};  // MD.1 (WireLaw)
// GU.1 (schema 20): a device's "curves" {param: {curve}} (model.h ControlCurve, pq/dsp/curve.h).
constexpr std::array<std::string_view, 6> kCurveShapeNames = {"linear", "exp", "log", "power", "scurve", "joined"};
constexpr std::array<std::string_view, 6> kCurveUnitNames = {"none", "hz", "db", "percent", "seconds", "cents"};
constexpr std::array<std::string_view, 3> kCurveModeNames = {"clip", "wrap", "signed"};
constexpr std::array<std::string_view, 2> kCurveOutputNames = {"none", "dbToGain"};
constexpr std::array<std::string_view, 7> kCurvePresetNames = {"custom", "linear", "octave", "exponential", "logarithmic", "exp0", "vca"};
// Schema 16 … 19's knob curve names (TX.knob-curves; migration 19 → 20 resolves them against the library).
constexpr std::array<std::string_view, 4> kControlSourceNames = {"cc", "pitchBend", "pressure", "note"};  // VP.9
constexpr std::array<std::string_view, 3> kTakeoverNames = {"pickup", "scale", "none"};
constexpr std::array<std::string_view, 5> kKnobCurveNames = {"default", "linear", "octave", "exponential", "logarithmic"};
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
    viewState(p, view);
    w_.endObject();
    out_ += "\n";
  }

  // VP.9: [{port?, channel, source, number, device, param, min, max, takeover}, …] (absent: none).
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
      w_.key("device");
      w_.integer(m.target.owner);
      w_.key("param");
      w_.string(PathSeg(&el, "param"), m.param);
      w_.key("min");
      w_.number(PathSeg(&el, "min"), m.min);
      w_.key("max");
      w_.number(PathSeg(&el, "max"), m.max);
      w_.key("takeover");
      w_.string(el, kTakeoverNames[static_cast<size_t>(m.takeover)]);
      w_.endObject();
    }
    w_.endArray();
  }

  // ---- T5.11: user-library files (library_files.h) ----
  void libraryHead(const PathSeg& root, std::string_view format, std::string_view name) {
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
  void presetFile(const std::vector<DevicePtr>& devices, const WireList& list, std::string_view name,
                  std::span<const uint8_t> pluginState = {}) {
    const PathSeg root;
    libraryHead(root, "pqpreset", name);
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

  void doubles(const PathSeg& at, const std::vector<double>& v) {
    w_.beginArray(false);
    for (size_t i = 0; i < v.size(); ++i) w_.number(PathSeg(&at, i), v[i]);
    w_.endArray();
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
  void wires(const PathSeg& at, const WireList& list) {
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
      w_.key("port");
      w_.string(PathSeg(&el, "port"), wr.port);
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
      w_.key("param");
      w_.string(PathSeg(&el, "param"), wr.param);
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
    w_.key("kind");
    w_.string(at, kDeviceKindNames[static_cast<size_t>(d.kind)]);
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
        curveObject(PathSeg(&cat, c.param), c.curve);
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

  // T5.3: an audio clip, tagged "kind": "audio", one line; every field written (the derived Off length too, which the
  // reader re-derives from the tempo map).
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
    w_.key("contentStartFrame");
    w_.number(PathSeg(&at, "contentStartFrame"), c.contentStartFrame);
    w_.key("seconds");
    w_.number(PathSeg(&at, "seconds"), c.seconds);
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
    w_.key("sourceBpm");
    w_.number(PathSeg(&at, "sourceBpm"), c.sourceBpm);
    w_.key("gainDb");
    w_.number(PathSeg(&at, "gainDb"), c.gainDb);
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
    w_.key("detuneCents");
    w_.number(PathSeg(&at, "detuneCents"), c.detuneCents);
    w_.key("reverse");
    w_.boolean(c.reverse);
    for (const auto& [key, f] : {std::pair<const char*, const AudioFade*>{"fadeIn", &c.fadeIn}, {"fadeOut", &c.fadeOut}}) {
      w_.key(key);
      w_.beginObject(false);
      w_.key("length");
      w_.integer(f->length);
      w_.key("curve");
      w_.number(PathSeg(&at, key), f->curve);
      w_.endObject();
    }
    w_.key("crossfadeIn");
    w_.integer(c.crossfadeIn);
    w_.key("tuning");
    assignment(PathSeg(&at, "tuning"), c.tuning);
    w_.key("active");
    w_.boolean(c.active);
    if (c.noEdgeFade) {  // FZ.x-fix: written only when set (no schema change)
      w_.key("noEdgeFade");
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
        if (n.placeIn != 0) {  // BR.H: dx / dy are the block's place in this group
          w_.key("in");
          w_.integer(n.placeIn);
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
    for (const auto& [id, win] : v.panelWindows)
      if (live(entityIds, id) && !win.empty()) pw.emplace_back(id, win);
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
    w_.endObject();
  }

  std::string& out_;
  Writer w_;
};

// ==== Decoder =====================================================================================================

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
    r_.failHere(PathSeg(&at_, key), "unknown key", ErrorCode::InvalidArgument);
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
  // GU.1: what migration 19 → 20 left for the library pass (parseProject: migrateToKnobPositions).
  bool valuesInUnits() const noexcept { return valuesInUnits_; }
  const std::vector<LegacyCurve>& legacyCurves() const noexcept { return legacy_; }
  int64_t libraryVersion() const noexcept { return libVersion_; }

  LoadedProject project() {
    const PathSeg root;
    // GU.1: "valuesInUnits" and "legacyCurves" exist only in what migration 19 → 20 hands the decoder (never written).
    static constexpr std::string_view K[] = {"schemaVersion", "timeline", "loop",    "locators", "tunings",
                                             "tracks",        "returns",  "master",  "view",     "wires", "samples",
                                             "valuesInUnits", "legacyCurves", "punch", "record", "defaultTuning",
                                             "controlMappings", "mtsEspSource"};
    enum { kVer, kTimeline, kLoop, kLocators, kTunings, kTracks, kReturns, kMaster, kView, kWires, kSamples, kUnits, kLegacy,
           kPunch, kRecord, kDefaultTuning, kControlMappings, kMtsEspSource };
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
        case kUnits: valuesInUnits_ = r_.readBool(at); break;
        case kPunch: np->punch = punch(at); break;      // T6.1
        case kRecord: np->record = record(at); break;  // T6.1
        case kDefaultTuning: np->defaultTuning = TuningId{ref(at)}; break;  // TU.3
        case kControlMappings: mappings = controlMappingList(at); break;  // VP.9
        case kMtsEspSource: np->mtsEspSource = TrackId{ref(at)}; break;   // VP.11
        case kLegacy: {
          r_.beginArray(at);
          for (size_t i = 0; r_.nextElement(at); ++i) {
            const PathSeg el(&at, i);
            static constexpr std::string_view LK[] = {"device", "param", "curve"};
            LegacyCurve lc;
            Members lm(r_, el, LK);
            for (int lk; (lk = lm.next()) >= 0;) {
              const PathSeg lf(&el, LK[static_cast<size_t>(lk)]);
              if (lk == 0) lc.device = DeviceId{static_cast<uint32_t>(r_.readInt(lf))};
              else if (lk == 1) lc.param = str(lf);
              else lc.curve = static_cast<uint8_t>(name(lf, kKnobCurveNames, "a knob curve"));
            }
            lm.require({0, 1, 2});
            legacy_.push_back(std::move(lc));
          }
          break;
        }
      }
    }
    m.require({kVer, kTimeline, kLoop, kLocators, kTunings, kTracks, kReturns, kMaster});
    r_.expectEnd(root);
    // TU.3: absent = the first tuning.
    if (!m.has(kDefaultTuning)) np->defaultTuning = np->tunings->front()->id;
    else if (!findTuning(*np, np->defaultTuning)) json::fail(PathSeg(&root, "defaultTuning"), "no tuning with this id");
    // T5.3: warp-Off lengths are derived from the tempo map (whatever the file says).
    for (std::vector<TrackPtr>* list : {&np->tracks, &np->returns})
      for (TrackPtr& t : *list) t = syncedTrack(*np->timeline, t);

    validate(root, *np);
    const PathSeg cmAt(&root, "controlMappings");
    for (size_t i = 0; i < mappings.size(); ++i)  // VP.9: against the whole project (the target's device)
      check(PathSeg(&cmAt, i), detail::checkControlMapping(*np, mappings[i]));
    std::sort(mappings.begin(), mappings.end(), [](const ControlMapping& a, const ControlMapping& b) { return a.target < b.target; });
    for (size_t i = 1; i < mappings.size(); ++i)
      if (mappings[i].target == mappings[i - 1].target) json::fail(cmAt, "two mappings of one param");
    if (!mappings.empty()) np->controlMappings = std::make_shared<const ControlMappingList>(std::move(mappings));
    out.project = np;
    out.view = resolveView(PathSeg(&root, "view"), rawView, *np);
    return out;
  }

  // ---- T5.11: user-library files (library_files.h). Keys 0, 1, 2 are "format", "schemaVersion", "name". ----
  void libraryKey(int k, const PathSeg& f, std::string_view format, std::string& name) {
    if (k == 0) {
      if (str(f) != format) r_.failValue(f, "format must be \"" + std::string(format) + "\"");
    } else if (k == 1) {
      const int64_t v = r_.readInt(f);
      libVersion_ = v;
      if (v > kSchemaVersion)
        r_.failValue(f, "the file was saved by a newer pqdaw (schema " + std::to_string(v) + "; this build reads up to " +
                            std::to_string(kSchemaVersion) + ")", ErrorCode::Unsupported);
      if (v < 7) r_.failValue(f, "library files start at schema 7");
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
    static constexpr std::string_view K[] = {"format", "schemaVersion", "name", "devices", "wires", "pluginState"};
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
        if (std::shared_ptr<const WireList> w = wireList(f)) out.blocks.wires = *w;
        continue;
      }
      if (k == 5) {  // VP.7: a plugin device's state
        if (!meta::decodeBase64(str(f), out.pluginState)) r_.failValue(f, "not base64");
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
      size_t top = 0;
      for (const DevicePtr& d : list) top += d->group.valid() ? 0 : 1;
      if (list.empty() || (group && (top != 1 || !isGroupDevice(*list.front()) || list.front()->group.valid())))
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
    // GU.1: a preset saved before schema 20 stores values, not knob positions (and no library converts it here).
    if (libVersion_ < 20 && out.device && !knobPositionsToConvert(*out.device).empty())
      json::fail(PathSeg(&root, "schemaVersion"),
                 "the preset was saved before knob positions (schema " + std::to_string(libVersion_) +
                     "); this version cannot convert it without the device library: make it again",
                 ErrorCode::Unsupported);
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
                                             "region",        "description", "pitches",     "mapping"};
    enum {
      kKind, kRef, kN, kEquave, kEquaveCents, kGen, kPeriod, kPpe, kRot, kModmos, kGenSeq, kStretch, kRegion,
      kDesc, kPitches, kMapping
    };
    constexpr std::array<std::string_view, 3> kKinds = {"edo", "mos", "scale"};
    int kind = -1;
    TuningDef d;
    int64_t n = 0;
    std::optional<tuning::Rational> equave;
    double equaveCents = 0.0;
    tuning::MosParams mos;
    ScaleDef scale;
    std::array<size_t, 16> pos{};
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
      }
      pos[static_cast<size_t>(k)] = r_.valueStart();
    }
    m.require({kKind, kRef});
    // Keys that belong to another kind.
    static constexpr std::array<uint32_t, 3> kAllowed = {
        (1u << kKind) | (1u << kRef) | (1u << kN) | (1u << kEquave) | (1u << kEquaveCents),
        (1u << kKind) | (1u << kRef) | (1u << kN) | (1u << kGen) | (1u << kPeriod) | (1u << kPpe) | (1u << kRot) |
            (1u << kModmos) | (1u << kGenSeq) | (1u << kStretch) | (1u << kRegion),
        (1u << kKind) | (1u << kRef) | (1u << kDesc) | (1u << kPitches) | (1u << kMapping)};
    for (int k = 0; k < 16; ++k)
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
    return d;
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
                                             "devices", "noteInput", "takes", "auditionTake", "frozen"};
    enum { kId, kKind, kName, kColour, kActive, kTuning, kMixer, kLanes, kClips, kChildren, kDevices, kNoteInput, kTakes,
           kAudition, kFrozen };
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
      }
      pos[static_cast<size_t>(k)] = r_.valueStart();
    }
    m.require({kId, kKind, kName, kColour, kActive, kTuning, kMixer, kDevices});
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
                                                     "editorSize", "configured", "module"};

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
    if (inst.version > t->version)
      r_.failValue(vat, "the state was saved by a newer pqdaw (" + inst.type + " version " + std::to_string(inst.version) +
                            "; this build reads up to " + std::to_string(t->version) + ")",
                   ErrorCode::Unsupported);
    if (inst.version < t->version) {  // the type upgrades older state
      if (t->upgradeData != nullptr) {
        Result<meta::DataPtr> up = t->upgradeData(inst.data, inst.version);
        if (!up) r_.failValue(vat, "cannot upgrade " + inst.type + " version " + std::to_string(inst.version) + ": " +
                                       up.error().message);
        inst.data = std::move(up.value());
        for (MetaLaneData& x : inst.laneData) {  // SL.5: its lanes' own records too
          Result<meta::DataPtr> lane = t->upgradeData(x.data, inst.version);
          if (!lane) r_.failValue(vat, "cannot upgrade " + inst.type + " version " + std::to_string(inst.version) + ": " +
                                           lane.error().message);
          x.data = std::move(lane.value());
        }
      }
      inst.version = t->version;
    }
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
    m.require({0, 1, 2});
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
    WireList v;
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
      m.require({0, 2, 4});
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
      c.curve = curveObject(f);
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
      static constexpr std::string_view K[] = {"port", "channel", "source", "number", "device", "param", "min", "max", "takeover"};
      ControlMapping cm;
      Members m(r_, el, K);
      for (int k; (k = m.next()) >= 0;) {
        const PathSeg f(&el, K[static_cast<size_t>(k)]);
        switch (k) {
          case 0: cm.port = str(f); break;
          case 1: cm.channel = static_cast<uint8_t>(std::clamp<int64_t>(r_.readInt(f), 0, 255)); break;
          case 2: cm.source = static_cast<ControlSourceKind>(name(f, kControlSourceNames, "a control source")); break;
          case 3: cm.number = static_cast<uint8_t>(std::clamp<int64_t>(r_.readInt(f), 0, 255)); break;
          case 4: cm.target.owner = static_cast<uint32_t>(r_.readInt(f)); break;
          case 5: cm.param = str(f); break;
          case 6: cm.min = r_.readDouble(f); break;
          case 7: cm.max = r_.readDouble(f); break;
          case 8: cm.takeover = static_cast<ControlTakeover>(name(f, kTakeoverNames, "a takeover mode")); break;
        }
      }
      m.require({1, 2, 3, 4, 5, 6, 7, 8});
      cm.target = ParamRef::device(DeviceId{cm.target.owner}, cm.param);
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
    else if (m.has(2))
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
        "groups", "written", "curves", "mode", "converted"};
    enum { kKind = 12, kSample, kWarp, kFrame, kSeconds, kBpm, kGain, kTranspose, kDetune, kReverse, kFadeIn, kFadeOut, kXfade,
           kMarkers, kWarpParams, kTake, kNoEdgeFade, kGroups, kWritten, kCurves, kMode, kConverted };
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
      m.require({0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10});
      // T7.13: the groups and written identities against the notes (keys come in any order, so after the whole clip).
      checkAt(m.has(kGroups) ? PathSeg(&at, "groups") : PathSeg(&at, "notes"), m.has(kGroups) ? jiStart : m.start(),
              detail::checkClipJi(note));
      const ClipId id = note.id;
      return ClipSlot{id, std::make_shared<const NoteClip>(std::move(note)), nullptr, take};
    }
    for (int k : {7, 10, 11, static_cast<int>(kGroups), static_cast<int>(kWritten), static_cast<int>(kCurves),
                  static_cast<int>(kMode), static_cast<int>(kConverted)})
      if (m.has(k)) json::fail(PathSeg(&at, K[static_cast<size_t>(k)]), "only note clips have this key");
    m.require({0, 1, 2, 3, 4, 5, 6, 8, 9, kKind, kSample, kWarp, kFrame, kSeconds, kBpm, kGain, kTranspose, kDetune,
               kReverse, kFadeIn, kFadeOut, kXfade});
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
      } else if (!findDevice(p, wl[i].from).track) {
        json::fail(PathSeg(&el, "from"), "no device with this id");
      }
      if (wl[i].toRecordInput()) {  // RT.1
        if (findTrackPtr(p, wl[i].recordInput) == nullptr) json::fail(PathSeg(&el, "audioIn"), "no track with this id");
      } else if (wl[i].toMixer()) {  // TX.all-free
        if (findTrackPtr(p, wl[i].mixer) == nullptr) json::fail(PathSeg(&el, "mixer"), "no track with this id");
      } else if (!findDevice(p, wl[i].to).track) {
        json::fail(PathSeg(&el, "to"), "no device with this id");
      }
      if (std::string e = detail::chainLinkProblem(p, wl[i]); !e.empty()) json::fail(PathSeg(&el, "chain"), e);  // L7
      for (size_t j = 0; j < i; ++j)
        if (wl[j].sameEnds(wl[i]))
          json::fail(el, "these two ports are already wired (wire " + std::to_string(wl[j].id.value) + ")");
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
    throw json::JsonFail{ErrorCode::InvalidArgument, "", std::move(msg), std::string_view::npos};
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
  struct RawView {
    std::vector<RawViewEntry> tracks, lanes;
    std::vector<RawNudge> nudges;  // T4.13 (optional "patch")
    std::vector<RawWindow> windows;  // GU.5 (optional "panels")
    std::vector<RawEditor> editors;  // VP.6 (optional "editors")
  };

  RawView view(const PathSeg& at) {
    RawView v;
    static constexpr std::string_view K[] = {"tracks", "lanes", "patch", "panels", "editors"};
    Members m(r_, at, K);
    for (int k; (k = m.next()) >= 0;) {
      const PathSeg list(&at, K[static_cast<size_t>(k)]);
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
                                                   "tuningWheel", "in", "slot"};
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
    if (!raw.windows.empty()) {  // GU.5: by group id
      std::vector<uint32_t> groupIds;
      forEachTrack(p, [&](const Track& t, const Track*) {
        for (const DevicePtr& d : t.devices)
          if (isGroupDevice(*d)) groupIds.push_back(d->id.value);
      });
      std::sort(groupIds.begin(), groupIds.end());
      const PathSeg list(&at, "panels");
      for (size_t i = 0; i < raw.windows.size(); ++i) {
        const RawWindow& e = raw.windows[i];
        const PathSeg el(&list, i);
        if (!std::binary_search(groupIds.begin(), groupIds.end(), e.id))
          json::fail(PathSeg(&el, "id"), "no group has this id", ErrorCode::InvalidArgument, e.pos);
        if (!v.panelWindows.emplace(e.id, e.win).second)
          json::fail(el, "duplicate view entry for this id", ErrorCode::InvalidArgument, e.pos);
      }
    }
    return v;
  }

  bool valuesInUnits_ = false;  // GU.1
  std::vector<LegacyCurve> legacy_;
  int64_t libVersion_ = kSchemaVersion;
  Reader r_;
  std::vector<uint32_t> ids_;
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

}  // namespace

// ==== Migrations ==================================================================================================

namespace {

// The tick resolution is part of the file format.
static_assert(kPpq == 221760, "changing PPQ needs a schema bump and a migration that rescales every stored tick");

// Schema 1 → 2 (T0.5-fix1): PPQ went from 27,720 to 221,760, so every stored tick is multiplied by 8. The tick
// fields are: loop.start/end, locators[].tick, timeline.tempo[].tick, lanes[].points[].tick (on every track,
// return, nested child and the master), clips[].start/length/contentStart, clips[].loop.start/end and
// clips[].notes[].start/length. Bars (time signatures), ids, BPM, view state and every other number are unchanged.
// Members of the wrong shape or type are left as they are for the decoder to report with their path; a tick that
// would overflow int64 when scaled is an error here (and anything beyond kMaxTicks is rejected by the decoder).
class TickScaler {
public:
  static constexpr int64_t kScale = 8;  // 221760 / 27720; fixed by history, independent of the current kPpq

  Status run(nlohmann::json& doc) {
    if (!doc.is_object()) return Ok{};
    if (auto* loop = member(doc, "loop")) {
      tick(*loop, "start", "$.loop");
      tick(*loop, "end", "$.loop");
    }
    each(doc, "locators", "$.locators", [&](nlohmann::json& l, const std::string& at) { tick(l, "tick", at); });
    if (auto* tl = member(doc, "timeline"))
      each(*tl, "tempo", "$.timeline.tempo", [&](nlohmann::json& p, const std::string& at) { tick(p, "tick", at); });
    each(doc, "tracks", "$.tracks", [&](nlohmann::json& t, const std::string& at) { track(t, at); });
    each(doc, "returns", "$.returns", [&](nlohmann::json& t, const std::string& at) { track(t, at); });
    if (auto* m = member(doc, "master")) track(*m, "$.master");
    if (!error_.empty()) return Error{ErrorCode::InvalidArgument, error_, {}};
    return Ok{};
  }

private:
  static nlohmann::json* member(nlohmann::json& obj, const char* key) {
    if (!obj.is_object()) return nullptr;
    const auto it = obj.find(key);
    return it == obj.end() ? nullptr : &*it;
  }

  template <class F>
  void each(nlohmann::json& obj, const char* key, const std::string& path, F&& f) {
    nlohmann::json* arr = member(obj, key);
    if (!arr || !arr->is_array()) return;
    for (size_t i = 0; i < arr->size(); ++i) f((*arr)[i], path + "[" + std::to_string(i) + "]");
  }

  void tick(nlohmann::json& obj, const char* key, const std::string& path) {
    nlohmann::json* v = member(obj, key);
    if (!v || !v->is_number_integer()) return;
    constexpr int64_t kLimit = std::numeric_limits<int64_t>::max() / kScale;
    if (v->is_number_unsigned()) {
      const uint64_t u = v->get<uint64_t>();
      if (u <= static_cast<uint64_t>(kLimit)) {
        *v = static_cast<int64_t>(u) * kScale;
        return;
      }
    } else {
      const int64_t t = v->get<int64_t>();
      if (t <= kLimit && t >= -kLimit) {
        *v = t * kScale;
        return;
      }
    }
    if (error_.empty()) error_ = path + "." + key + ": tick out of range";
  }

  void track(nlohmann::json& t, const std::string& at) {
    each(t, "lanes", at + ".lanes", [&](nlohmann::json& lane, const std::string& la) {
      each(lane, "points", la + ".points", [&](nlohmann::json& p, const std::string& pa) { tick(p, "tick", pa); });
    });
    each(t, "clips", at + ".clips", [&](nlohmann::json& c, const std::string& ca) {
      tick(c, "start", ca);
      tick(c, "length", ca);
      tick(c, "contentStart", ca);
      if (auto* loop = member(c, "loop")) {
        tick(*loop, "start", ca + ".loop");
        tick(*loop, "end", ca + ".loop");
      }
      each(c, "notes", ca + ".notes", [&](nlohmann::json& n, const std::string& na) {
        tick(n, "start", na);
        tick(n, "length", na);
      });
    });
    each(t, "children", at + ".children", [&](nlohmann::json& c, const std::string& ca) { track(c, ca); });
  }

  std::string error_;
};

Status migrateTicksPpq27720To221760(nlohmann::json& doc) { return TickScaler().run(doc); }

// Schema 2 → 3 (T4.1, QUESTIONS Q129): device chains. Every track gets "devices": [] (GU.11: the stock default
// instrument this step gave a MIDI track is not a block any more: such a track loads with no instrument). Members of the
// wrong shape are left for the decoder to report.
class ChainAdder {
public:
  Status run(nlohmann::json& doc) {
    if (!doc.is_object()) return Ok{};
    maxId(doc);
    for (const char* list : {"tracks", "returns"})
      if (auto it = doc.find(list); it != doc.end() && it->is_array())
        for (nlohmann::json& t : *it) track(t);
    if (auto it = doc.find("master"); it != doc.end()) track(*it);
    if (next_ > 0xFFFFFFFEull) return Error{ErrorCode::InvalidArgument, "no id left for the default instruments", {}};
    return Ok{};
  }

private:
  void maxId(const nlohmann::json& node) {
    if (node.is_object()) {
      for (auto it = node.begin(); it != node.end(); ++it) {
        if (it.key() == "id" && it->is_number_unsigned()) {
          next_ = std::max<uint64_t>(next_, it->get<uint64_t>() + 1);
        } else if (it.key() == "id" && it->is_number_integer()) {
          const int64_t v = it->get<int64_t>();
          if (v >= 0) next_ = std::max<uint64_t>(next_, static_cast<uint64_t>(v) + 1);
        }
        maxId(*it);
      }
    } else if (node.is_array()) {
      for (const nlohmann::json& e : node) maxId(e);
    }
  }
  void track(nlohmann::json& t) {
    if (!t.is_object() || t.contains("devices")) return;
    nlohmann::json chain = nlohmann::json::array();
    // (GU.11: the M3 default instrument it inserted, "BasicSynth", is not a block: a MIDI track of such a file loads
    // with no instrument — silent — and the id counter is not advanced.)
    if (auto c = t.find("children"); c != t.end() && c->is_array())
      for (nlohmann::json& child : *c) track(child);
    t["devices"] = std::move(chain);
  }
  uint64_t next_ = 1;
};

Status migrateDefaultInstrumentToChain(nlohmann::json& doc) { return ChainAdder().run(doc); }

// 3 → 4 (T4.7): schema 4 adds the optional top-level "wires" list; a schema-3 file has none, so nothing changes.
Status migrateAddWires(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 4 → 5 (T4.4-fix1): schema 5 adds the optional per-device "source" (a user device's own patch text); every device of
// a schema-4 file plays its stock patch, so nothing changes. Self-contained (renumber, do not merge, if another schema
// step lands first).
Status migrateAddUserDeviceSource(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 5 → 6 (T4.8): schema 6 lets a device hold a "rack" (chains, macro mappings, options); a schema-5 file has no rack, so
// nothing changes. Self-contained: it reads nothing the other steps write.
Status migrateAddRacks(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 6 → 7 (T5.3): schema 7 adds audio tracks ("kind": "audio"), audio clips (tagged "kind": "audio" in a track's
// "clips") and the optional top-level "samples" table; a schema-6 file has none of them, so nothing changes.
// Self-contained (renumber, do not merge, if another schema step lands first).
Status migrateAddAudio(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 7 → 8 (T4.17): schema 8 lets a device carry its own "name"; a schema-7 file has none (every device shows its patch's
// default name), so nothing changes. Self-contained (renumber, do not merge, if another schema step lands first).
Status migrateAddDeviceNames(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 8 → 9 (T4.18): schema 9 lets an automation lane's "param" be a device parameter ({"kind": "deviceParam", "owner",
// "name"}), a chain's volume / pan ({"kind": "chainMixer", "owner", "name": "volume" | "pan"}) or a wire amount
// ({"kind": "wireAmount", "owner"}); a schema-8 file has none, so nothing changes. Self-contained (renumber, do not
// merge, if another schema step lands first).
Status migrateAddDeviceAutomation(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 9 → 10 (TMM.3): schema 10 lets a device carry "meta" (meta-module state by name path) and a device's patch be
// "meta:<type>"; a schema-9 file has neither, so nothing changes. Self-contained (renumber, do not merge, if another
// schema step lands first).
Status migrateAddMetaModules(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 10 → 11 (TMM.10-fix1, SPEC §15 2026-11-01 "notes are a signal"): schema 11 lets a chain meta device carry
// "chainInput", and what a meta device plays follows from the signal reaching it (pq/document/meta.h chainStages),
// never from its kind. Two rewrites keep a schema-10 file's meaning:
//   1. a list the note source reaches (a MIDI track's own list, an Instrument Rack's chains) whose first ACTIVE device
//      is a meta device of kind "audioEffect" played nothing there (no voice run started: it heard silence, or its
//      rack chain did not play); it gets "chainInput": "-" (unplugged), so it still hears no note;
//   2. every meta device takes its position's kind ("instrument" first where instruments go, else "audioEffect").
// Not kept: a Phase accumulator continuing a voice run read the run's signal as phase modulation and the note's
// frequency implicitly; that implicit note is gone (its chain input is its frequency: QUESTIONS Q?-TMM.10-fix1-a).
// Self-contained (renumber, do not merge, if another schema step lands first).
class MetaChainMigrator {
public:
  Status run(nlohmann::json& doc) {
    if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
    for (const char* list : {"tracks", "returns"})
      if (auto it = doc.find(list); it != doc.end() && it->is_array())
        for (nlohmann::json& t : *it) track(t);
    if (auto it = doc.find("master"); it != doc.end()) track(*it);
    return Ok{};
  }

private:
  static bool isMeta(const nlohmann::json& d) {
    if (!d.is_object() || d.contains("rack")) return false;
    const auto p = d.find("patch");
    return p != d.end() && p->is_string() && p->get<std::string>().starts_with(kMetaDevicePrefix);
  }
  static bool kindIs(const nlohmann::json& d, std::string_view k) {
    const auto it = d.find("kind");
    return it != d.end() && it->is_string() && it->get<std::string>() == k;
  }
  void list(nlohmann::json& l, bool notes) {
    if (!l.is_array()) return;
    // (GU.11: the chain input "-" this step gave a meta device not at the notes is gone with Device::chainInput.)
    for (size_t i = 0; i < l.size(); ++i) {
      nlohmann::json& d = l[i];
      if (isMeta(d)) d["kind"] = i == 0 && notes ? "instrument" : "audioEffect";
      if (!d.is_object()) continue;
      const auto r = d.find("rack");
      if (r == d.end() || !r->is_object()) continue;
      const bool instrumentRack = kindIs(d, "instrument");
      if (auto c = r->find("chains"); c != r->end() && c->is_array())
        for (nlohmann::json& ch : *c)
          if (ch.is_object())
            if (auto dl = ch.find("devices"); dl != ch.end()) list(*dl, instrumentRack);
    }
  }
  void track(nlohmann::json& t) {
    if (!t.is_object()) return;
    if (auto d = t.find("devices"); d != t.end()) list(*d, kindIs(t, "midi"));
    if (auto c = t.find("children"); c != t.end() && c->is_array())
      for (nlohmann::json& child : *c) track(child);
  }
};

Status migrateMetaChainSignals(nlohmann::json& doc) { return MetaChainMigrator().run(doc); }

// 11 → 12 (TMM.10-fix2): a wire may carry "notes" (a MIDI track's note source) instead of "from". Every schema-11 wire
// has "from": nothing to rewrite. Self-contained (renumber, do not merge, if another schema step lands first).
Status migrateAddNoteWires(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 12 → 13 (TX.patching, SPEC §15 2026-11-01 "a wire adds its value in the target param's own units"): a schema-13
// wire without "law" ADDS its signal in its target's units and has no amount; every schema-12 wire is the knob-travel
// law (Q135), so each gets "law": "travel" and keeps its "amount" — an old project sounds exactly as it did. Devices may
// carry "free" (out of the series; none in schema 12). Self-contained (renumber, do not merge, if another schema step
// lands first).
// (TX.all-free: a main-port wire — "mixer", or "port" / "param" "" — exists only from schema 17 on; one in a relabelled
// file is left as it is.)
bool mainPortWire(const nlohmann::json& w) {
  const auto empty = [&](const char* k) {
    const auto it = w.find(k);
    return it != w.end() && it->is_string() && it->get<std::string>().empty();
  };
  return w.contains("mixer") || empty("port") || empty("param");
}

Status migrateWireLaws(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  if (auto it = doc.find("wires"); it != doc.end() && it->is_array())
    for (nlohmann::json& w : *it)
      if (w.is_object() && !mainPortWire(w)) w["law"] = "depth", w["bipolar"] = true;  // (MD.1: Travel's successor)
  return Ok{};
}

// 13 → 14 (TX.groups, model.h "Groups"): a device may carry "group" (a member of that group device; a group device's
// "patch" is "Group"). Schema 13 has neither: nothing to rewrite. Self-contained (renumber, do not merge, if another
// schema step lands first).
Status migrateAddGroups(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 14 → 15 (TX.groups-fix1, model.h "Modulation wires"): a wire may carry "chain": true (a grouped series' chain link,
// planned and summed first). A schema-14 group's series wires are plain wires and keep lowering exactly as they did
// (Ctrl+Shift+G reads such a group's series back from its wires): nothing to rewrite. Self-contained (renumber, do not
// merge, if another schema step lands first).
Status migrateAddChainLinks(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 15 → 16 (TX.knob-curves): devices may carry "curves" (none in schema 15). Wires: nothing (MD.1 deleted the "units"
// law this step gave TX.patching's added wires; such a wire loads Raw — no user projects, CLAUDE.md rule 6).
Status migrateUnitsWires(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 16 → 17 (TX.all-free, SPEC §15 2026-11-03 "everything is free; the chain is just cables"; main_path.h): a track's
// devices are blocks and its series is wires. Each track's chain — its own devices without "free", in list order — becomes
// main links: the track's source → the first ("notes": <track>, "port": ""), each → the next, the last → the track's
// mixer ("mixer": <track>; an empty chain: the source straight into the mixer), "port" / "param" "" (the main ports).
// "free" goes (a free device is simply off the path; group members were free). Rack chains stay lists. The lowering
// compiles the path as the chain was compiled (the same IR: every project renders bit for bit as before,
// tests/app/test_all_free.cpp). New wire ids continue above the largest "id" in the file, in track order (tracks
// depth-first, returns, master), appended to "wires" (sorted by id). Self-contained (renumber, do not merge, if another
// schema step lands first).
class ChainWirer {
public:
  Status run(nlohmann::json& doc) {
    if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
    maxId(doc);
    // A track that has a main link already (a file relabelled by hand: schema 16 had none) keeps its wiring.
    if (auto w = doc.find("wires"); w != doc.end() && w->is_array())
      for (const nlohmann::json& x : *w) {
        if (!x.is_object()) continue;
        const auto port = x.find("port");
        if (const auto n = x.find("notes"); n != x.end() && port != x.end() && port->is_string() && port->get<std::string>().empty())
          wired_.push_back(*n);
        if (const auto m = x.find("mixer"); m != x.end()) wired_.push_back(*m);
      }
    for (const char* list : {"tracks", "returns"})
      if (auto it = doc.find(list); it != doc.end() && it->is_array())
        for (nlohmann::json& t : *it) track(t);
    if (auto it = doc.find("master"); it != doc.end()) track(*it);
    if (next_ > 0xFFFFFFFEull) return Error{ErrorCode::InvalidArgument, "no id left for the chain's wires", {}};
    stripFree(doc);  // any device left (a rack chain's, a library file's: presets, user devices)
    if (!links_.empty()) {
      nlohmann::json& wires = doc["wires"];
      if (!wires.is_array()) wires = nlohmann::json::array();
      for (nlohmann::json& l : links_) wires.push_back(std::move(l));
    }
    return Ok{};
  }

private:
  void maxId(const nlohmann::json& node) {
    if (node.is_object()) {
      for (auto it = node.begin(); it != node.end(); ++it) {
        if (it.key() == "id" && it->is_number_unsigned()) {
          next_ = std::max<uint64_t>(next_, it->get<uint64_t>() + 1);
        } else if (it.key() == "id" && it->is_number_integer()) {
          const int64_t v = it->get<int64_t>();
          if (v >= 0) next_ = std::max<uint64_t>(next_, static_cast<uint64_t>(v) + 1);
        }
        maxId(*it);
      }
    } else if (node.is_array()) {
      for (const nlohmann::json& e : node) maxId(e);
    }
  }
  static void stripFree(nlohmann::json& node) {
    if (node.is_object()) {
      if (node.contains("patch")) node.erase("free");
      for (auto it = node.begin(); it != node.end(); ++it) stripFree(*it);
    } else if (node.is_array()) {
      for (nlohmann::json& e : node) stripFree(e);
    }
  }
  void link(const nlohmann::json& from, bool source, const nlohmann::json& to, bool mixer) {
    nlohmann::json w = nlohmann::json::object();
    w["id"] = next_++;
    w[source ? "notes" : "from"] = from;
    w["port"] = "";
    w[mixer ? "mixer" : "to"] = to;
    w["param"] = "";
    links_.push_back(std::move(w));
  }
  void track(nlohmann::json& t) {
    if (!t.is_object()) return;
    const auto id = t.find("id");
    if (id != t.end() && id->is_number_integer() && std::find(wired_.begin(), wired_.end(), *id) == wired_.end()) {
      std::vector<nlohmann::json> chain;
      if (auto d = t.find("devices"); d != t.end() && d->is_array())
        for (nlohmann::json& dev : *d) {
          if (!dev.is_object()) continue;
          bool isFree = false;
          if (auto f = dev.find("free"); f != dev.end()) {
            isFree = f->is_boolean() && f->get<bool>();
            dev.erase(f);
          }
          if (!isFree)
            if (auto di = dev.find("id"); di != dev.end()) chain.push_back(*di);
        }
      if (chain.empty()) {
        link(*id, true, *id, true);
      } else {
        link(*id, true, chain.front(), false);
        for (size_t i = 0; i + 1 < chain.size(); ++i) link(chain[i], false, chain[i + 1], false);
        link(chain.back(), false, *id, true);
      }
    }
    if (auto c = t.find("children"); c != t.end() && c->is_array())
      for (nlohmann::json& child : *c) track(child);
  }
  uint64_t next_ = 1;
  std::vector<nlohmann::json> links_;
  std::vector<nlohmann::json> wired_;  // ids of tracks with a main link already
};

Status migrateChainToCables(nlohmann::json& doc) { return ChainWirer().run(doc); }

// 17 → 18 (TX.pan-laws, model.h PanMode): a track's mixer may carry "panMode" (absent: Balance, the default of every
// track since schema 18). A schema-17 MIDI track panned with constant power (the only law that differed): each gets
// "panMode": "constantPower", so an old project sounds exactly as it did. Self-contained (renumber, do not merge, if
// another schema step lands first).
void constantPowerMidi(nlohmann::json& t) {
  if (!t.is_object()) return;
  if (const auto k = t.find("kind"); k != t.end() && k->is_string() && k->get<std::string>() == "midi")
    if (auto m = t.find("mixer"); m != t.end() && m->is_object()) (*m)["panMode"] = "constantPower";
  if (auto c = t.find("children"); c != t.end() && c->is_array())
    for (nlohmann::json& child : *c) constantPowerMidi(child);
}

Status migratePanLaws(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  if (auto it = doc.find("tracks"); it != doc.end() && it->is_array())
    for (nlohmann::json& t : *it) constantPowerMidi(t);
  return Ok{};
}

// 18 → 19 (IG.1-2): nothing in the JSON ("single" wires and group polyphony settings are new). The structural part —
// each MIDI track's instrument wrapped into an instrument group — runs on the decoded model (parseProject:
// migrateToInstrumentGroups), where the main paths and the meta types are known.
Status migrateAddInstrumentGroups(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 19 → 20 (GU.1, docs/plans/GU.md "Curves"): params store KNOB POSITIONS (0 … 1) instead of values, and a device's
// "curves" are curve objects instead of TX.knob-curves' names. The positions need each param's curve, which only the
// device library knows, so the JSON step only marks the file — "valuesInUnits": true at the top, every device's
// "curves" moved to a top-level "legacyCurves": [{"device", "param", "curve": name}] — and parseProject converts the
// decoded model with LoadOptions::devices (migrateToKnobPositions: positions through the nearest-position rule, the
// named curves as curve objects, device automation lanes' points too); without the library such a file is refused
// unless it holds nothing to convert. Self-contained (renumber, do not merge, if another schema step lands first).
void moveLegacyCurves(nlohmann::json& devices, nlohmann::json& out) {
  if (!devices.is_array()) return;
  for (nlohmann::json& d : devices) {
    if (!d.is_object()) continue;
    if (auto c = d.find("curves"); c != d.end()) {
      if (c->is_object() && d.contains("id"))
        for (auto it = c->begin(); it != c->end(); ++it)
          out.push_back(nlohmann::json{{"device", d["id"]}, {"param", it.key()}, {"curve", it.value()}});
      d.erase(c);
    }
    if (auto r = d.find("rack"); r != d.end() && r->is_object())
      if (auto ch = r->find("chains"); ch != r->end() && ch->is_array())
        for (nlohmann::json& chain : *ch)
          if (chain.is_object())
            if (auto ds = chain.find("devices"); ds != chain.end()) moveLegacyCurves(*ds, out);
  }
}
void moveTrackCurves(nlohmann::json& t, nlohmann::json& out) {
  if (!t.is_object()) return;
  if (auto d = t.find("devices"); d != t.end()) moveLegacyCurves(*d, out);
  if (auto c = t.find("children"); c != t.end() && c->is_array())
    for (nlohmann::json& child : *c) moveTrackCurves(child, out);
}
Status migrateKnobPositions(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  nlohmann::json legacy = nlohmann::json::array();
  for (const char* list : {"tracks", "returns"})
    if (auto it = doc.find(list); it != doc.end() && it->is_array())
      for (nlohmann::json& t : *it) moveTrackCurves(t, legacy);
  if (auto m = doc.find("master"); m != doc.end()) moveTrackCurves(*m, legacy);
  doc["valuesInUnits"] = true;
  if (!legacy.empty()) doc["legacyCurves"] = std::move(legacy);
  return Ok{};
}

// 20 → 21 (GU.3, pq/document/panel.h): a group device may carry "panel"; nothing to convert.
Status migrateAddPanels(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 21 → 22 (T6.1, docs/plans/M6.md): recording inputs, note input, take lanes, punch, record settings, warp markers and
// the time-stretch modes are new keys whose absence is their default; nothing to convert.
Status migrateAddRecording(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

// 22 → 23 (RT.1): nothing to change (Audio In cables are new).
Status migrateAddAudioIn(nlohmann::json& doc) {
  if (!doc.is_object()) return Error{ErrorCode::InvalidArgument, "not an object", {}};
  return Ok{};
}

constexpr Migration kBuiltinMigrations[] = {
    {1, migrateTicksPpq27720To221760},
    {2, migrateDefaultInstrumentToChain},
    {3, migrateAddWires},
    {4, migrateAddUserDeviceSource},
    {5, migrateAddRacks},
    {6, migrateAddAudio},
    {7, migrateAddDeviceNames},
    {8, migrateAddDeviceAutomation},
    {9, migrateAddMetaModules},
    {10, migrateMetaChainSignals},
    {11, migrateAddNoteWires},
    {12, migrateWireLaws},
    {13, migrateAddGroups},
    {14, migrateAddChainLinks},
    {15, migrateUnitsWires},
    {16, migrateChainToCables},
    {17, migratePanLaws},
    {18, migrateAddInstrumentGroups},
    {19, migrateKnobPositions},
    {20, migrateAddPanels},
    {21, migrateAddRecording},
    {22, migrateAddAudioIn},
};
static_assert(std::size(kBuiltinMigrations) == static_cast<size_t>(kSchemaVersion - 1),
              "one built-in migration per schema step");

}  // namespace

std::span<const Migration> builtinMigrations() noexcept { return kBuiltinMigrations; }

Result<std::string> serializeProject(const Project& p, const ViewState& view) {
  std::string out;
  size_t notes = 0, audio = 0;
  forEachTrack(p, [&](const Track& t, const Track*) {
    for (const ClipSlot& c : t.clips) {
      notes += c.clip ? c.clip->notes.size() : 0;
      audio += c.audio ? 1 : 0;
    }
  });
  out.reserve(4096 + notes * 112 + audio * 560);  // T5.x-perf-audio: an audio clip line is ~520 bytes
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
  std::string migrated;
  int64_t version = 0;
  try {
    version = readSchemaVersion(text);
    if (version > kSchemaVersion) {
      return Error{ErrorCode::Unsupported,
                   "$.schemaVersion: the project was saved by a newer pqdaw (schema " + std::to_string(version) +
                       "; this build reads up to " + std::to_string(kSchemaVersion) + ")",
                   {std::string(options.fileName), 0, 0}};
    }
    if (version < kSchemaVersion) {
      // Precise syntax errors first (positions in the original text), then the generic DOM migration.
      Reader syntax(text);
      const PathSeg root;
      syntax.skipValue(root);
      syntax.expectEnd(root);
      nlohmann::json doc = nlohmann::json::parse(text.begin(), text.end());
      for (int64_t v = version; v < kSchemaVersion; ++v) {
        const Migration* step = nullptr;
        for (const Migration& m : options.migrations)
          if (m.from == v && m.fn) step = &m;
        if (!step)
          return Error{ErrorCode::Unsupported, "$.schemaVersion: no migration from schema version " + std::to_string(v),
                       {std::string(options.fileName), 0, 0}};
        if (Status s = step->fn(doc); !s)
          return Error{s.error().code,
                       "$: migrating schema " + std::to_string(v) + " to " + std::to_string(v + 1) + " failed: " +
                           s.error().message,
                       {std::string(options.fileName), 0, 0}};
        doc["schemaVersion"] = v + 1;
      }
      migrated = doc.dump(2);
    }
  } catch (const json::JsonFail& f) {
    return toError(f, text, options.fileName, true);
  } catch (const std::exception& e) {
    return Error{ErrorCode::Parse, std::string("$: ") + e.what(), {std::string(options.fileName), 0, 0}};
  }

  const bool wasMigrated = version < kSchemaVersion;
  const std::string_view body = wasMigrated ? std::string_view(migrated) : text;
  try {
    Decoder d(body);
    LoadedProject out = d.project();
    out.fileSchemaVersion = static_cast<int32_t>(version);
    if (version < 19 && out.project) {  // IG.1-2: the model part of 18 → 19 (instrument_groups.h)
      Project p = *out.project;
      if (migrateToInstrumentGroups(p)) out.project = std::make_shared<const Project>(std::move(p));
    }
    if (d.valuesInUnits() && out.project) {  // GU.1: the model part of 19 → 20
      Project p = *out.project;
      if (Status st = migrateToKnobPositions(p, options.devices, d.legacyCurves()); !st)
        return Error{st.error().code, "$: migrating schema 19 to 20 failed: " + st.error().message,
                     {std::string(options.fileName), 0, 0}};
      out.project = std::make_shared<const Project>(std::move(p));
    }
    if (out.project) out.project = mathTextsRefreshed(out.project);  // MX.16: circuits that print as programs now
    return out;
  } catch (const json::JsonFail& f) {
    return toError(f, body, options.fileName, !wasMigrated);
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
Result<std::string> serializeGroupPreset(const BlockSet& blocks, std::string_view name) {
  if (blocks.devices.empty() || !isGroupDevice(*blocks.devices.front()) || blocks.devices.front()->group.valid())
    return Error{ErrorCode::InvalidArgument, "$.devices: a group preset starts with its group", {}};
  return encodeLibrary([&](Encoder& e) { e.presetFile(blocks.devices, blocks.wires, name); });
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
