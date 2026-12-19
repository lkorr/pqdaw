// AL.1: Ableton Live Sets into the project — see pq/document/als_import.h.

#include "pq/document/als_import.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <map>
#include <optional>
#include <unordered_map>

#include <pugixml.hpp>
#include <zlib.h>

#include "edit_common.h"
#include "pq/core/file_io.h"
#include "pq/document/input_map.h"
#include "pq/document/modules.h"
#include "pq/dsp/curve.h"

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

// AL.2: every <Name><Manual Value="…"/> under `n` (four levels deep at most), by path ("Lfo/Frequency").
void readParams(pugi::xml_node n, const std::string& prefix, int depth, AlsDevice& d) {
  for (pugi::xml_node c : n.children()) {
    if (c.type() != pugi::node_element) continue;
    const std::string path = prefix.empty() ? std::string(c.name()) : prefix + "/" + c.name();
    if (const pugi::xml_node m = c.child("Manual")) {
      if (const pugi::xml_attribute v = m.attribute("Value")) {
        const std::string_view t = v.value();
        d.params[path] = t == "true" ? 1.0 : t == "false" ? 0.0 : v.as_double();
      }
      continue;
    }
    if (depth < 3 && c.first_child()) readParams(c, path, depth + 1, d);
  }
}
AlsDevice deviceOf(pugi::xml_node n) {
  AlsDevice d;
  d.name = n.name();
  readParams(n, {}, 0, d);
  d.on = d.param("On", 1.0) >= 0.5;
  return d;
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
  // The sample: Live 10+ FileRef/Path and RelativePath values; Live 9 RelativePathElement dirs + Name.
  const pugi::xml_node fr = c.child("SampleRef").child("FileRef");
  k.path = valStr(fr, "Path");
  if (pugi::xml_node rp = fr.child("RelativePath"); rp && rp.attribute("Value")) {
    k.relativePath = rp.attribute("Value").as_string();
  } else if (rp) {
    for (pugi::xml_node d : rp.children("RelativePathElement")) k.relativePath += std::string(d.attribute("Dir").as_string()) + "/";
    k.relativePath += valStr(fr, "Name");
  }
  if (k.path.empty() && !valStr(fr, "Name").empty() && k.relativePath.empty()) k.relativePath = valStr(fr, "Name");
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
  for (pugi::xml_node d : chain.child("DeviceChain").child("Devices").children()) a.devices.push_back(deviceOf(d));
  return a;
}

}  // namespace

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

Ticks beatTicks(double beats) { return static_cast<Ticks>(std::llround(beats * static_cast<double>(kPpq))); }
float gainDb(double linear, float floor = kMinVolumeDb, float ceil = kMaxVolumeDb) {
  if (!(linear > 0.0)) return floor;
  return static_cast<float>(std::clamp(20.0 * std::log10(linear), static_cast<double>(floor), static_cast<double>(ceil)));
}

// Where a clip's sample is on this disk: its absolute path, else relative to the .als, else by name in its Samples
// folder. Empty: not found.
std::string findSample(const AlsClip& c, const std::string& alsDir) {
  std::error_code ec;
  auto exists = [&](const fs::path& p) { return !p.empty() && fs::is_regular_file(p, ec); };
  if (!c.path.empty()) {
    const fs::path p = pathFromUtf8(c.path);
    if (exists(p)) return utf8Of(p);
  }
  const fs::path dir = pathFromUtf8(alsDir);
  if (!c.relativePath.empty() && !alsDir.empty()) {
    const fs::path p = dir / pathFromUtf8(c.relativePath);
    if (exists(p)) return utf8Of(p.lexically_normal());
  }
  std::string name = c.relativePath.empty() ? c.path : c.relativePath;
  if (const size_t k = name.find_last_of("/\\"); k != std::string::npos) name = name.substr(k + 1);
  if (!name.empty() && !alsDir.empty() && fs::is_directory(dir / "Samples", ec))
    for (fs::recursive_directory_iterator it(dir / "Samples", ec), end; !ec && it != end; it.increment(ec))
      if (it->is_regular_file(ec) && utf8Of(it->path().filename()) == name) return utf8Of(it->path());
  return {};
}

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

std::vector<std::string> AlsImportReport::lines() const {
  std::vector<std::string> v;
  v.push_back(count(tracks, "track", "tracks") + " (" + count(groups, "group", "groups") + ", " + count(returns, "return", "returns") +
              "), " + count(midiClips, "MIDI clip", "MIDI clips") + " (" + count(notes, "note", "notes") + "), " +
              count(audioClips, "audio clip", "audio clips") + ", " + count(automationLanes, "automation lane", "automation lanes"));
  v.push_back(timingImported ? "Tempo, time signatures, locators and loop imported"
                             : "The set's tempo, time signatures, locators and loop were not applied (the project has clips)");
  if (sessionClips)
    v.push_back("Skipped " + count(sessionClips, "Session View clip", "Session View clips") + " (pqdaw has no Session View)");
  if (devices) v.push_back(count(devices, "device", "devices") + " imported (Live's stock effects as their pqdaw counterparts)");
  if (!skippedDevices.empty()) {
    std::string s = "Devices not imported (no counterpart): ";
    for (size_t i = 0; i < skippedDevices.size(); ++i) s += (i ? ", " : "") + skippedDevices[i];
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
  auto take = [&](Command c) { return sc.push(std::move(c)); };
  auto takeAll = [&](EditResult& r) -> Status {
    if (!r) return std::move(r).error();
    for (Command& c : batchOf(*r).commands) PQ_DOC_TRY(take(std::move(c)));
    return ok();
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
  rep.timingImported = opt.replaceProject || !projectHasClips(p);
  if (rep.timingImported) {
    std::vector<TempoPoint> tempo;
    if (set.tempoEnv.empty()) {
      tempo.push_back({0, std::clamp(set.tempo, kMinBpm, kMaxBpm), TempoCurve::Step});
    } else {
      if (set.tempoEnv.front().time > 0.0) tempo.push_back({0, std::clamp(set.tempoEnv.front().value, kMinBpm, kMaxBpm), TempoCurve::Step});
      for (const AlsPoint& q : set.tempoEnv) {
        const Ticks t = std::max<Ticks>(0, beatTicks(q.time));
        if (!tempo.empty() && tempo.back().tick == t) tempo.pop_back();  // Live's steps: two points at one time
        tempo.push_back({t, std::clamp(q.value, kMinBpm, kMaxBpm), TempoCurve::Linear});
      }
      // A step in Live is two points at one time: the earlier of them ends a ramp there.
    }
    PQ_DOC_TRY(take(SetTempoMap{std::move(tempo)}));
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

  // 2. The tracks, in the set's order: groups first in their place, members moved into them; returns at the end.
  std::map<int32_t, TrackId> byLiveId;
  std::vector<std::pair<const AlsTrack*, TrackId>> made;
  std::vector<TrackId> returns;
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
                               t.colour >= 0 ? alsColour(t.colour) : Colour{});
    PQ_DOC_TRY(takeAll(c));
    const TrackId id = c->tracks.at(0);
    if (nested) PQ_DOC_TRY(take(MoveTrack{id, parent->second, kAppend}));
    else if (kind != TrackKind::Return) after = id;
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

  // 4. The clips.
  std::map<std::string, SampleId> samples;  // absolute path → table entry
  for (const auto& [t, id] : made) {
    if (t->kind != AlsTrack::Kind::Midi && t->kind != AlsTrack::Kind::Audio) continue;
    const Track* track = findTrackPtr(*sc.snap, id);
    if (track == nullptr) return notFound("an imported track went missing");
    InputPitchMapPtr map;
    for (const AlsClip& c : t->clips) {
      const Ticks start = std::max<Ticks>(0, beatTicks(c.start));
      const Ticks length = std::max<Ticks>(1, beatTicks(c.end - c.start));
      const Colour colour = c.colour >= 0 ? alsColour(c.colour) : track->colour;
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
          n.pitch = k.mapped ? k.id : map->atHz(440.0 * std::exp2((an.key - 69) / 12.0), 0.5).id;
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
      const std::string abs = findSample(c, opt.alsDir);
      if (abs.empty() || !opt.probe) {
        rep.missingSamples.push_back(c.relativePath.empty() ? c.path : c.relativePath);
        continue;
      }
      SampleId sid;
      if (const auto it = samples.find(abs); it != samples.end()) {
        sid = it->second;
      } else {
        Result<SampleRef> s = makeSampleRef(ids, abs, opt.projectDir, opt.probe);
        if (!s) {
          rep.missingSamples.push_back(abs + " (" + s.error().message + ")");
          continue;
        }
        sid = s->id;
        samples[abs] = sid;
        PQ_DOC_TRY(take(AddSample{*s}));
      }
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
      const double tempoHere = std::clamp(set.tempo, kMinBpm, kMaxBpm);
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
        a.seconds = std::max(1e-3, (c.end - c.start) * 60.0 / tempoHere);
        a.fadeIn = AudioFade{beatTicks(c.fadeIn * tempoHere / 60.0), 0.0f};
        a.fadeOut = AudioFade{beatTicks(c.fadeOut * tempoHere / 60.0), 0.0f};
      }
      PQ_DOC_TRY(take(AddClip{id, nullptr, std::make_shared<const AudioClip>(std::move(a)), {}}));
      ++rep.audioClips;
    }
  }
  // 5. AL.2: the devices, onto each track's path in their order: Live's stock effects as our modules, parameters in our
  // units; the others named in the report.
  {
    std::map<std::string, uint32_t> skipped;
    auto member = [&](DeviceId root, std::string_view name) -> DeviceId {  // the shallowest member named so
      const DeviceLoc loc = findDevice(*sc.snap, root);
      if (loc.device == nullptr) return {};
      std::vector<DeviceId> level{root};
      for (int depth = 0; depth < 8 && !level.empty(); ++depth) {
        std::vector<DeviceId> next;
        for (const DevicePtr& d : loc.track->devices)
          if (std::find(level.begin(), level.end(), d->group) != level.end()) {
            if (d->name == name) return d->id;
            if (isGroupDevice(*d)) next.push_back(d->id);
          }
        level = std::move(next);
      }
      return {};
    };
    // Value block `name` of `root` to `units` (its curve's units, clamped to its range); a value it has not: left alone.
    auto setUnits = [&](DeviceId root, std::string_view name, double units) -> Status {
      const DeviceId v = member(root, name);
      const Device* dev = v.valid() ? findDevice(*sc.snap, v).device : nullptr;
      const dsp::Curve* cv = dev != nullptr ? dev->curve(kValueParam) : nullptr;
      if (cv == nullptr || !std::isfinite(units)) return ok();
      const double u = std::clamp(units, std::min(cv->min, cv->max), std::max(cv->min, cv->max));
      return take(SetDeviceParam{v, std::string(kValueParam), dsp::curvePosition(*cv, dsp::curveOutput(*cv, u), 0.0)});
    };
    auto dbOf = [](double linear) { return linear > 1e-9 ? 20.0 * std::log10(linear) : -200.0; };
    auto pick = [](double v, std::initializer_list<double> table) {
      const size_t i = static_cast<size_t>(std::clamp<long>(std::lround(v), 0, static_cast<long>(table.size()) - 1));
      return *(table.begin() + i);
    };
    // Live's AutoFilter cutoff: a pitch (MIDI note) → Hz.
    auto noteHz = [](double note) { return 440.0 * std::exp2((note - 69.0) / 12.0); };
    auto add = [&](TrackId track, const char* key, DeviceId& m) -> Status {
      EditResult a = addDevice(*sc.snap, ids, track, std::string(kModuleItemPrefix) + key, DeviceKind::AudioEffect, kAppend);
      if (!a) return std::move(a).error();
      m = a->devices.empty() ? DeviceId{} : a->devices.front();
      return takeAll(a);
    };
    // The LFO inside Auto Pan / Auto Filter / Chorus-Ensemble from Live's Lfo record (Hz rates only; a synced one keeps
    // ours).
    auto lfo = [&](DeviceId m, const AlsDevice& d) -> Status {
      if (d.param("Lfo/RateType", 0.0) < 0.5) PQ_DOC_TRY(setUnits(m, "Rate", d.param("Lfo/Frequency", 1.0)));
      PQ_DOC_TRY(setUnits(m, "Stereo Phase", std::fmod(d.param("Lfo/Phase", 180.0), 360.0) / 360.0));
      return ok();
    };
    auto place = [&](TrackId track, const AlsDevice& d) -> Result<bool> {
      const std::string& n = d.name;
      DeviceId m;
      if (n == "StereoGain") {
        PQ_DOC_TRY(add(track, "utility", m));
        PQ_DOC_TRY(setUnits(m, "Gain", dbOf(d.param("Gain", 1.0))));
        PQ_DOC_TRY(setUnits(m, "Width", d.param("StereoWidth", 1.0)));
        PQ_DOC_TRY(setUnits(m, "Balance", d.param("Balance", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Mono", d.param("Mono", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Mute", d.param("Mute", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Phase L", d.param("PhaseInvertL", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Phase R", d.param("PhaseInvertR", 0.0)));
      } else if (n == "Eq8") {
        PQ_DOC_TRY(add(track, "eq", m));
        // Our EQ's default bands go; each band Live has on comes as one of ours (its Mode: the type, a cut's slope the
        // stages; ParameterA: the stereo / left setting).
        std::vector<DeviceId> old;
        for (const DevicePtr& x : findDevice(*sc.snap, m).track->devices)
          if (x->name.rfind("Band ", 0) == 0 && groupContains(findDevice(*sc.snap, m).track->devices, m, x->id)) old.push_back(x->id);
        for (const DeviceId b : old) {
          EditResult rb = removeBand(*sc.snap, ids, b);
          PQ_DOC_TRY(takeAll(rb));
        }
        struct Mode {
          uint32_t type, stages;
        };
        constexpr Mode kModes[] = {{1, 4}, {1, 1}, {5, 1}, {4, 1}, {3, 1}, {6, 1}, {0, 1}, {0, 4}};
        for (int i = 0; i < 8; ++i) {
          const std::string b = "Bands." + std::to_string(i) + "/ParameterA/";
          if (d.param(b + "IsOn", 0.0) < 0.5) continue;
          const Mode md = kModes[std::clamp<long>(std::lround(d.param(b + "Mode", 3.0)), 0, 7)];
          EditResult ab = addBand(*sc.snap, ids, m, 1, md.type, d.param(b + "Freq", 1000.0), d.param(b + "Gain", 0.0));
          if (!ab) return std::move(ab).error();
          const DeviceId band = ab->devices.empty() ? DeviceId{} : ab->devices.front();
          PQ_DOC_TRY(takeAll(ab));
          if (!band.valid()) continue;
          PQ_DOC_TRY(setUnits(band, "Q", d.param(b + "Q", 0.7071)));
          if (md.stages != 1) {
            EditResult st = setBandStages(*sc.snap, band, md.stages);
            PQ_DOC_TRY(takeAll(st));
          }
        }
        PQ_DOC_TRY(setUnits(m, "Output", d.param("GlobalGain", 0.0)));
      } else if (n == "FilterEQ3") {
        // (Live's EQ Three, by its documented parameter names — no set of ours had one to check against.)
        PQ_DOC_TRY(add(track, "eq_three", m));
        PQ_DOC_TRY(setUnits(m, "Low", dbOf(d.param("GainLo", 1.0))));
        PQ_DOC_TRY(setUnits(m, "Mid", dbOf(d.param("GainMid", 1.0))));
        PQ_DOC_TRY(setUnits(m, "High", dbOf(d.param("GainHi", 1.0))));
        PQ_DOC_TRY(setUnits(m, "Kill Low", d.param("LowOn", 1.0) >= 0.5 ? 0.0 : 1.0));
        PQ_DOC_TRY(setUnits(m, "Kill Mid", d.param("MidOn", 1.0) >= 0.5 ? 0.0 : 1.0));
        PQ_DOC_TRY(setUnits(m, "Kill High", d.param("HighOn", 1.0) >= 0.5 ? 0.0 : 1.0));
        PQ_DOC_TRY(setUnits(m, "FreqLow", d.param("FreqLo", 250.0)));
        PQ_DOC_TRY(setUnits(m, "FreqHigh", d.param("FreqHi", 2500.0)));
      } else if (n == "Compressor2") {
        PQ_DOC_TRY(add(track, "compressor", m));
        PQ_DOC_TRY(setUnits(m, "Threshold", dbOf(d.param("Threshold", 0.1))));
        PQ_DOC_TRY(setUnits(m, "Ratio", d.param("Ratio", 4.0)));
        PQ_DOC_TRY(setUnits(m, "Attack", d.param("Attack", 2.0) / 1000.0));
        PQ_DOC_TRY(setUnits(m, "Release", d.param("Release", 50.0) / 1000.0));
        PQ_DOC_TRY(setUnits(m, "Auto", d.param("AutoReleaseControlOnOff", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Makeup", d.param("Gain", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Knee", d.param("Knee", 6.0)));
        PQ_DOC_TRY(setUnits(m, "Dry/Wet", d.param("DryWet", 1.0)));
        PQ_DOC_TRY(setUnits(m, "Lookahead", pick(d.param("LookAhead", 0.0), {0.0, 0.001, 0.010})));
        const double model = d.param("Model", 0.0);  // Peak, RMS, Expand
        PQ_DOC_TRY(setUnits(m, "Detector", model >= 0.5 && model < 1.5 ? 1.0 : 0.0));
        PQ_DOC_TRY(setUnits(m, "Law", model >= 1.5 ? 1.0 : 0.0));
      } else if (n == "GlueCompressor") {
        PQ_DOC_TRY(add(track, "compressor", m));
        PQ_DOC_TRY(setUnits(m, "Threshold", d.param("Threshold", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Ratio", pick(d.param("Ratio", 0.0), {2.0, 4.0, 10.0})));
        PQ_DOC_TRY(setUnits(m, "Attack", pick(d.param("Attack", 0.0), {0.00001, 0.0001, 0.0003, 0.001, 0.003, 0.01, 0.03})));
        const double rel = d.param("Release", 0.0);
        if (rel >= 5.5) PQ_DOC_TRY(setUnits(m, "Auto", 1.0));
        else PQ_DOC_TRY(setUnits(m, "Release", pick(rel, {0.1, 0.2, 0.4, 0.6, 0.8, 1.2})));
        PQ_DOC_TRY(setUnits(m, "Makeup", d.param("Makeup", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Dry/Wet", d.param("DryWet", 1.0)));
      } else if (n == "Limiter") {
        PQ_DOC_TRY(add(track, "limiter", m));
        PQ_DOC_TRY(setUnits(m, "Gain", d.param("Gain", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Ceiling", d.param("Ceiling", -0.3)));
        PQ_DOC_TRY(setUnits(m, "Release", d.param("Release", 300.0) / 1000.0));
        PQ_DOC_TRY(setUnits(m, "Auto", d.param("AutoRelease", 1.0)));
        PQ_DOC_TRY(setUnits(m, "Lookahead", pick(d.param("Lookahead", 1.0), {0.0015, 0.003, 0.006})));
      } else if (n == "Saturator") {
        PQ_DOC_TRY(add(track, "saturator", m));
        PQ_DOC_TRY(setUnits(m, "Drive", d.param("PreDrive", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Output", d.param("PostDrive", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Dry/Wet", d.param("DryWet", 1.0)));
      } else if (n == "AutoFilter") {
        PQ_DOC_TRY(add(track, "auto_filter", m));
        // Type: lowpass, highpass, bandpass, notch (Morph keeps ours); Slope on: 24 dB (2 stages), off: 12.
        const double type = d.param("FilterType", 0.0);
        if (type < 3.5) PQ_DOC_TRY(setUnits(m, "Type", pick(type, {0.0, 1.0, 2.0, 3.0})));
        PQ_DOC_TRY(setUnits(m, "Stages", d.param("Slope", 1.0) >= 0.5 ? 2.0 : 1.0));
        PQ_DOC_TRY(setUnits(m, "Frequency", noteHz(d.param("Cutoff", 100.0))));
        // Resonance 0 … 1.25 → Q 0.707 … ≈ 9 (an approximation: Live's resonance is its own scale).
        PQ_DOC_TRY(setUnits(m, "Q", 0.7071 * std::exp2(3.0 * d.param("Resonance", 0.0))));
        PQ_DOC_TRY(setUnits(m, "Drive", d.param("Drive", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Attack", d.param("Attack", 6.0) / 1000.0));
        PQ_DOC_TRY(setUnits(m, "Release", d.param("Release", 200.0) / 1000.0));
        PQ_DOC_TRY(setUnits(m, "LFO Amount", d.param("LfoAmount", 0.0) / 100.0));
        PQ_DOC_TRY(lfo(m, d));
      } else if (n == "AutoPan") {
        PQ_DOC_TRY(add(track, "auto_pan", m));
        PQ_DOC_TRY(setUnits(m, "Amount", d.param("Lfo/LfoAmount", 1.0)));
        PQ_DOC_TRY(setUnits(m, "Invert", d.param("Lfo/LfoInvert", 0.0)));
        PQ_DOC_TRY(lfo(m, d));
      } else if (n == "Chorus2") {
        PQ_DOC_TRY(add(track, "chorus", m));
        PQ_DOC_TRY(setUnits(m, "Mode", d.param("Mode", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Rate", d.param("Rate", 1.0)));
        PQ_DOC_TRY(setUnits(m, "Amount", d.param("Amount", 0.5)));
        PQ_DOC_TRY(setUnits(m, "Feedback", d.param("Feedback", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Invert", d.param("InvertFeedback", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Width", d.param("Width", 1.0)));
        PQ_DOC_TRY(setUnits(m, "High-pass", d.param("HighpassEnabled", 0.0) >= 0.5 ? d.param("HighpassFrequency", 20.0) : 20.0));
        PQ_DOC_TRY(setUnits(m, "Warmth", d.param("Warmth", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Dry/Wet", d.param("DryWet", 0.5)));
      } else if (n == "Flanger") {
        PQ_DOC_TRY(add(track, "phaser", m));
        PQ_DOC_TRY(setUnits(m, "Mode", 1.0));
        PQ_DOC_TRY(setUnits(m, "Time", d.param("DelayTime", 2.5) / 1000.0));
        PQ_DOC_TRY(setUnits(m, "Feedback", d.param("Feedback", 0.0)));
        PQ_DOC_TRY(setUnits(m, "Invert", d.param("FeedbackSign", 0.0)));
        PQ_DOC_TRY(setUnits(m, "LFO Amount", d.param("LfoAmount", 0.5)));
        PQ_DOC_TRY(setUnits(m, "Safe Bass", d.param("Hipass", 5.0)));
        PQ_DOC_TRY(setUnits(m, "Dry/Wet", d.param("DryWet", 1.0)));
      } else if (n == "Reverb") {
        PQ_DOC_TRY(add(track, "reverb", m));
        PQ_DOC_TRY(setUnits(m, "Decay", d.param("DecayTime", 2000.0) / 1000.0));
        PQ_DOC_TRY(setUnits(m, "Predelay", d.param("PreDelay", 2.5) / 1000.0));
      } else {
        return false;
      }
      if (!d.on) PQ_DOC_TRY(take(SetDeviceActive{m, false}));
      return true;
    };
    auto chain = [&](const AlsTrack& t, TrackId id) -> Status {
      for (const AlsDevice& d : t.devices) {
        Result<bool> placed = place(id, d);
        if (!placed) return std::move(placed).error();
        if (*placed) ++rep.devices;
        else ++skipped[d.name];
      }
      return ok();
    };
    for (const auto& [t, id] : made) PQ_DOC_TRY(chain(*t, id));
    if (p.master) PQ_DOC_TRY(chain(set.master, p.master->id));
    for (const auto& [name, n] : skipped) rep.skippedDevices.push_back(n > 1 ? name + " \xC3\x97" + std::to_string(n) : name);
  }
  batchOf(e).commands = std::move(sc.done);
  if (report != nullptr) *report = std::move(rep);
  return e;
}

}  // namespace ops
}  // namespace pq::doc
