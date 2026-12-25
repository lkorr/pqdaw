// FZ.2: frozen-track renders (pq/app/freeze_service.h).
#include "pq/core/file_io.h"
#include "pq/app/freeze_service.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <exception>
#include <fstream>
#include <limits>
#include <set>
#include <sstream>
#include <system_error>
#include <unordered_map>

#include <nlohmann/json.hpp>

#include "pq/app/export_render.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/region_groove.h"
#include "pq/document/samples.h"
#include "pq/document/serialize.h"
#include "pq/jit/compiler.h"
#include "pq/media/wav_file.h"

namespace pq::app {

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

Error freezeError(const std::string& m) { return Error{ErrorCode::InvalidArgument, "freeze: " + m, {}}; }

double nowSeconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

uint64_t fnv(std::string_view s, uint64_t h = 1469598103934665603ull) noexcept {
  for (const char c : s) {
    h ^= static_cast<unsigned char>(c);
    h *= 1099511628211ull;
  }
  return h;
}

void removeQuietly(const fs::path& p) {
  std::error_code ec;
  fs::remove(p, ec);
}

bool frozenable(const doc::Track& t) noexcept {
  return t.active && (t.kind == doc::TrackKind::Midi || t.kind == doc::TrackKind::Audio);
}
// Whether an audio track's Audio In cable is heard through it (lower.h monitorGate: under Monitor In only).
bool hearsCable(const doc::Track& t) noexcept {
  return t.kind == doc::TrackKind::Audio && doc::monitorGate(t.mixer, true) > 0.0f;
}
// Whether an audio track plays a live input (Ext. In) now: no render can hold that.
bool hearsLiveInput(const doc::Track& t) noexcept {
  return t.kind == doc::TrackKind::Audio && t.active && !t.mixer.audioIn.none() && doc::monitorGate(t.mixer, false) > 0.0f;
}
// A track whose source is a sum of other tracks: a block of it may hear any of them.
bool sumTrack(const doc::Track& t) noexcept {
  return t.kind == doc::TrackKind::Group || t.kind == doc::TrackKind::Return || t.kind == doc::TrackKind::Master;
}
// A tuning's or a groove's lane: it drives that slot from whatever track it lives on.
bool slotLane(const doc::LanePtr& l) noexcept {
  return !doc::isTrackParam(l->param.kind) && !doc::isDeviceParamKind(l->param.kind);
}

// ---- What cannot be heard (AF.0) ---- One place per type: the render document as it is hashed and rendered has these
// cleared (heardDocument), and two render documents that differ in nothing else are the same render
// (sameRenderDocument). Each returns `p` itself when there is nothing to clear. (What lowering reads must never be
// cleared here: "AF.0: clearing what cannot be heard changes no lowered patch" in tests/app/test_freeze.cpp.)
doc::ClipPtr heard(const doc::ClipPtr& p) {
  const doc::Colour none{};
  if (!p || (p->name.empty() && p->colour == none && p->signature == TimeSignature{})) return p;
  auto n = std::make_shared<doc::NoteClip>(*p);
  n->name.clear();
  n->colour = none;
  n->signature = TimeSignature{};  // display only
  return n;
}
// Whether an audio clip reads a tuning (audio_clip.h audioPitchRatio).
bool readsTuning(const doc::AudioClip& c) noexcept {
  return c.transpose.unit == doc::TransposeUnit::Steps && c.transpose.steps != 0 && doc::warpTransposes(c.warp);
}
doc::AudioClipPtr heard(const doc::AudioClipPtr& p) {
  const doc::Colour none{};
  if (!p || (p->name.empty() && p->colour == none && (readsTuning(*p) || p->tuning == doc::TuningAssignment{}))) return p;
  auto n = std::make_shared<doc::AudioClip>(*p);
  n->name.clear();
  n->colour = none;
  if (!readsTuning(*n)) n->tuning = {};
  return n;
}
doc::DevicePtr heard(const doc::DevicePtr& p) {
  if (!p || (p->name.empty() && !p->panel && !p->defaultPosition && p->editorW == 0.0f && p->editorH == 0.0f &&
             p->configured.empty() && p->module.empty() && p->preset.empty()))
    return p;
  auto n = std::make_shared<doc::Device>(*p);
  n->name.clear();
  n->panel = nullptr;  // (its displays' taps only show)
  n->defaultPosition.reset();
  n->editorW = n->editorH = 0.0f;
  n->configured.clear();
  n->module.clear();
  n->preset.clear();
  return n;
}
doc::TuningSlotPtr heard(const doc::TuningSlotPtr& p) {
  if (!p || (p->name.empty() && p->colour == doc::Colour{})) return p;
  return std::make_shared<const doc::TuningSlot>(doc::TuningSlot{p->id, {}, {}, p->def});
}
doc::GrooveSlotPtr heard(const doc::GrooveSlotPtr& p) {
  if (!p || (p->name.empty() && p->colour == doc::Colour{})) return p;
  auto n = std::make_shared<doc::GrooveSlot>(*p);
  n->name.clear();
  n->colour = doc::Colour{};
  return n;
}

// The entries two lists do not share by address become their heard forms in both; every other comparison is left to the
// types' own operator== (so a new field counts as heard until heard() clears it).
template <class P>
void meet(P& a, P& b) {
  if (a == b) return;
  a = heard(a);
  b = heard(b);
}
template <class P>
void meetLists(std::vector<P>& a, std::vector<P>& b) {
  if (a.size() == b.size())  // (else they differ anyway)
    for (size_t i = 0; i < a.size(); ++i) meet(a[i], b[i]);
}
void meetClips(std::vector<doc::ClipSlot>& a, std::vector<doc::ClipSlot>& b) {
  if (a.size() != b.size()) return;
  for (size_t i = 0; i < a.size(); ++i) {
    meet(a[i].clip, b[i].clip);
    meet(a[i].audio, b[i].audio);
  }
}
bool sameTracks(const std::vector<doc::TrackPtr>& a, const std::vector<doc::TrackPtr>& b);
bool sameTrack(const doc::TrackPtr& a, const doc::TrackPtr& b) {
  if (a == b) return true;
  if (!a || !b || !sameTracks(a->children, b->children) || a->takes.size() != b->takes.size()) return false;
  doc::Track x = *a, y = *b;
  y.children = x.children;  // (compared above)
  meetLists(x.devices, y.devices);
  meetClips(x.clips, y.clips);
  for (size_t i = 0; i < x.takes.size(); ++i) {
    if (x.takes[i] == y.takes[i]) continue;
    doc::TakeLane l = *x.takes[i], m = *y.takes[i];
    meetClips(l.clips, m.clips);
    if (!(l == m)) return false;
    y.takes[i] = x.takes[i];
  }
  return x == y;
}
bool sameTracks(const std::vector<doc::TrackPtr>& a, const std::vector<doc::TrackPtr>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (!sameTrack(a[i], b[i])) return false;
  return true;
}

doc::TrackPtr heardTrack(const doc::TrackPtr& p) {
  if (!p) return p;
  auto n = std::make_shared<doc::Track>(*p);
  for (doc::TrackPtr& c : n->children) c = heardTrack(c);
  for (doc::DevicePtr& d : n->devices) d = heard(d);
  auto clips = [](std::vector<doc::ClipSlot>& v) {
    for (doc::ClipSlot& c : v) {
      c.clip = heard(c.clip);
      c.audio = heard(c.audio);
    }
  };
  clips(n->clips);
  for (doc::TakeLanePtr& l : n->takes) {
    auto m = std::make_shared<doc::TakeLane>(*l);
    clips(m->clips);
    l = std::move(m);
  }
  return n;
}
template <class P>
std::shared_ptr<const std::vector<P>> heardList(const std::shared_ptr<const std::vector<P>>& l) {
  if (!l) return l;
  std::vector<P> v = *l;
  for (P& x : v) x = heard(x);
  return std::make_shared<const std::vector<P>>(std::move(v));
}
// A render document with everything that cannot be heard cleared: what is hashed and what is rendered.
doc::Snapshot heardDocument(const doc::Project& p) {
  auto q = std::make_shared<doc::Project>(p);
  q->tunings = heardList(p.tunings);
  q->grooves = heardList(p.grooves);
  for (doc::TrackPtr& t : q->tracks) t = heardTrack(t);
  for (doc::TrackPtr& t : q->returns) t = heardTrack(t);
  q->master = heardTrack(p.master);
  return q;
}

// What the own contribution cannot depend on, cleared (the mixer's live inputs stay: arm and monitor gate an audio
// track's clips and input).
doc::Mixer normalMixer(const doc::Mixer& m) {
  doc::Mixer n;
  n.arm = m.arm;
  n.monitor = m.monitor;
  n.audioIn = m.audioIn;
  n.midiIn = m.midiIn;
  return n;
}

// A track of the render document. `content`: it is kept (blocks, clips, device lanes); otherwise an empty container
// (an ancestor of a kept track: its tuning assignment). `full` (H3: its output reaches a sum F hears): its mixer and
// mixer lanes stay (solo cleared; sends and an output to tracks `kept` does not hold dropped). Of its take lanes only the
// one that plays stays. Tuning and groove lanes are left to freezeDocument.
template <class Kept>
std::shared_ptr<doc::Track> normalTrack(const doc::Track& t, bool content, bool full, const Kept& kept) {
  if (!content) {  // (AF.0: its tuning and groove are resolved on the kept tracks: freezeDocument)
    auto c = std::make_shared<doc::Track>(doc::makeTrack(t.id, t.kind, {}));
    c->colour = doc::Colour{};
    c->active = t.active;
    return c;
  }
  auto n = std::make_shared<doc::Track>(t);
  n->name.clear();
  n->colour = doc::Colour{};
  n->frozen = false;
  if (full) {
    n->mixer.solo = false;
    std::erase_if(n->mixer.sends, [&](const doc::Send& s) { return !kept(s.target); });
    if (n->mixer.output.kind == doc::OutputKind::Track && !kept(n->mixer.output.track))
      n->mixer.output = doc::Output{doc::OutputKind::None, {}};
  } else {
    n->mixer = normalMixer(t.mixer);
  }
  n->lanes.clear();
  for (const doc::LanePtr& l : t.lanes) {
    if (doc::isDeviceParamKind(l->param.kind)) {
      n->lanes.push_back(l);
    } else if (full && doc::isTrackParam(l->param.kind) && l->param.kind != doc::ParamKind::TrackSolo &&
               (l->param.kind != doc::ParamKind::TrackSend || kept(doc::TrackId{l->param.target}))) {
      n->lanes.push_back(l);
    }
  }
  for (doc::ClipSlot& c : n->clips) c.take = doc::LaneId{};  // display only
  const doc::TakeLane* playing = t.takeLane(t.auditionTake);
  n->takes.clear();
  if (playing != nullptr) {
    auto l = std::make_shared<doc::TakeLane>(*playing);
    l->name.clear();
    for (doc::ClipSlot& c : l->clips) c.take = doc::LaneId{};
    n->takes.push_back(std::move(l));
  } else {
    n->auditionTake = doc::LaneId{};
  }
  return n;
}

std::string keyField(uint64_t v) { return hex64(v); }

// A frozen track has one render; a sleeping track's (AF.3) are named by their keys.
fs::path metaPath(const fs::path& dir, doc::TrackId track, const FreezeKey& key, bool sleep) {
  return sleep ? (dir / pathFromUtf8(freezeFileName(track, key))).replace_extension(".json") : dir / pathFromUtf8(std::to_string(track.value) + ".json");
}

// The render a cache `.json` describes, if it matches `key` and its WAV exists.
std::optional<FreezeService::Render> lookupCache(const fs::path& dir, doc::TrackId track, const FreezeKey& key, bool sleep = false) {
  std::error_code ec;
  const fs::path meta = metaPath(dir, track, key, sleep);
  if (!fs::is_regular_file(meta, ec)) return std::nullopt;
  std::ifstream in(meta, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  const json j = json::parse(ss.str(), nullptr, false);
  if (!j.is_object()) return std::nullopt;
  auto str = [&](const char* k) { return j.contains(k) && j[k].is_string() ? j[k].get<std::string>() : std::string(); };
  auto num = [&](const char* k) { return j.contains(k) && j[k].is_number_integer() ? j[k].get<uint64_t>() : 0ull; };
  if (num("version") != 2 || num("rate") != key.rate || str("engine") != keyField(key.engine) ||
      str("tempo") != keyField(key.tempo) || str("tunings") != keyField(key.tunings) ||
      str("content") != keyField(key.content) || str("samples") != keyField(key.samples))
    return std::nullopt;
  const std::string file = str("file");
  if (file.empty() || file.find_first_of("/\\") != std::string::npos) return std::nullopt;
  const fs::path wav = dir / pathFromUtf8(file);
  if (!fs::is_regular_file(wav, ec) || fs::file_size(wav, ec) == 0) return std::nullopt;
  FreezeService::Render r;
  r.track = track;
  r.path = utf8Of(wav);
  r.frames = num("frames");
  r.channels = static_cast<uint32_t>(num("channels"));
  r.rate = static_cast<uint32_t>(num("rate"));
  r.current = true;
  if (r.frames == 0 || r.channels == 0 || r.channels > 2) return std::nullopt;
  return r;
}

Status writeCacheMeta(const fs::path& dir, doc::TrackId track, const FreezeKey& key, const fs::path& wav,
                      uint64_t frames, uint32_t channels, bool sleep = false) {
  json j;
  j["version"] = 2;
  j["track"] = track.value;
  j["rate"] = key.rate;
  j["engine"] = keyField(key.engine);
  j["tempo"] = keyField(key.tempo);
  j["tunings"] = keyField(key.tunings);
  j["content"] = keyField(key.content);
  j["samples"] = keyField(key.samples);
  j["file"] = utf8Of(wav.filename());
  j["frames"] = frames;
  j["channels"] = channels;
  const fs::path meta = metaPath(dir, track, key, sleep);
  fs::path tmp = meta;
  tmp += ".part";
  {
    std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
    o << j.dump(2);
    if (!o) return freezeError("cannot write " + utf8Of(tmp));
  }
  std::error_code ec;
  fs::rename(tmp, meta, ec);
  if (ec) {
    removeQuietly(tmp);
    return freezeError("cannot write " + utf8Of(meta) + ": " + ec.message());
  }
  return Ok{};
}

// The 32-bit float WAV renderPass writes into (opened at begin: the bus's channel count).
class OwnSink final : public engine::AudioSink {
public:
  explicit OwnSink(fs::path path) : path_(std::move(path)) {}
  Status begin(uint32_t ch, uint32_t rate, uint64_t) override {
    channels = ch;
    open_ = true;
    w_.enableRf64(longWavLimit());  // M2: a long render becomes RF64 instead of failing at 4 GiB
    return w_.open(path_, ch, rate);
  }
  Status write(const float* const* ch, uint32_t frames) override { return w_.write(ch, frames); }
  Status end() override {
    if (!open_) return Ok{};
    open_ = false;
    return w_.close();
  }
  uint32_t channels = 0;

private:
  fs::path path_;
  media::WavWriter w_;
  bool open_ = false;
};

}  // namespace

std::string hex64(uint64_t v) {
  char b[17];
  std::snprintf(b, sizeof(b), "%016llx", static_cast<unsigned long long>(v));
  return b;
}

std::string freezeFileName(doc::TrackId track, const FreezeKey& key) {
  return std::to_string(track.value) + "-" + std::to_string(key.rate) + "-" +
         hex64(key.content ^ (key.engine * 0x9E3779B97F4A7C15ull) ^ (key.samples * 0xBF58476D1CE4E5B9ull)) + ".wav";
}

// ---- The render document ----------------------------------------------------------------------------------------

FreezeIndex::FreezeIndex(const doc::Project& p) : p_(p) {
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track* up) {
    track.emplace(t.id.value, &t);
    parent.emplace(t.id.value, up);
    all.push_back(&t);
    for (const doc::LanePtr& l : t.lanes)
      if (slotLane(l)) slotLanes.push_back(&l);
  });
}

const std::unordered_map<uint32_t, const doc::Track*>& FreezeIndex::owner() const {
  if (owner_.empty())
    for (const doc::Track* t : all)
      for (const doc::DevicePtr& d : t->devices) owner_.emplace(d->id.value, t);
  return owner_;
}

const doc::Track* FreezeIndex::sourceOf(const doc::Wire& w) const {
  const auto& m = w.fromNoteSource() || w.fromMixerOut() ? track : owner();
  const auto it = m.find(w.fromNoteSource() ? w.noteSource.value : w.fromMixerOut() ? w.mixerOut.value : w.from.value);
  return it != m.end() ? it->second : nullptr;
}

const doc::Track* FreezeIndex::targetOf(const doc::Wire& w) const {
  const auto& m = w.toMixer() || w.toRecordInput() ? track : owner();
  const auto it = m.find(w.toMixer() ? w.mixer.value : w.toRecordInput() ? w.recordInput.value : w.to.value);
  return it != m.end() ? it->second : nullptr;
}

const std::vector<const doc::Wire*>& FreezeIndex::into(const doc::Track* t) const {
  if (!wired_) {
    wired_ = true;
    for (const doc::Wire& w : doc::wiresOf(p_))
      if (const doc::Track* to = targetOf(w)) into_[to].push_back(&w);
    bus_ = doc::busCables(p_);
    for (const doc::Wire& w : bus_)
      if (const doc::Track* to = targetOf(w)) into_[to].push_back(&w);
  }
  static const std::vector<const doc::Wire*> none;
  const auto it = into_.find(t);
  return it != into_.end() ? it->second : none;
}

const std::vector<uint32_t>* FreezeIndex::rewired(const doc::Project& q) const {
  const doc::WireList& a = doc::wiresOf(q);
  if (rewiredFrom_ != &a) {
    rewiredFrom_ = &a;
    rewired_.reset();
    const doc::WireList& b = doc::wiresOf(p_);
    size_t head = 0, tail = 0;  // what the two lists begin and end with alike
    const size_t n = std::min(a.size(), b.size());
    while (head < n && a[head] == b[head]) ++head;
    while (tail < n - head && a[a.size() - 1 - tail] == b[b.size() - 1 - tail]) ++tail;
    if (a.size() + b.size() - 2 * (head + tail) <= 16) {
      std::vector<uint32_t> to;
      auto add = [&](const doc::Project& p, const doc::WireList& l) {
        for (size_t i = head; i < l.size() - tail; ++i) {
          if (l[i].toMixer()) to.push_back(l[i].mixer.value);
          else if (l[i].toRecordInput()) to.push_back(l[i].recordInput.value);
          else if (const doc::Track* t = doc::findDevice(p, l[i].to).track) to.push_back(t->id.value);
        }
      };
      add(q, a);
      add(p_, b);
      std::sort(to.begin(), to.end());
      rewired_ = std::move(to);
    }
  }
  return rewired_ ? &*rewired_ : nullptr;
}

bool FreezeSource::unchangedIn(const doc::Snapshot& s, const FreezeIndex& ix) {
  if (!from || sums) return false;
  if (s == from) return true;
  const doc::Project& p = *s;
  const doc::Project& q = *from;
  if (p.timeline != q.timeline || p.tunings != q.tunings || p.grooves != q.grooves || p.defaultTuning != q.defaultTuning ||
      p.masterGroove != q.masterGroove || p.loopOversample != q.loopOversample || p.samples != q.samples)
    return false;
  auto now = [&](const doc::Track* t) {
    const auto it = ix.track.find(t->id.value);
    return it != ix.track.end() ? it->second : nullptr;
  };
  if (lanes.size() != ix.slotLanes.size()) return false;
  for (size_t i = 0; i < lanes.size(); ++i)
    if (lanes[i] != ix.slotLanes[i]->get()) return false;
  if (p.wires != q.wires) {  // a cable matters where it ends (kept tracks are found from their targets back)
    const std::vector<uint32_t>* to = ix.rewired(q);
    if (to == nullptr) return false;
    for (const doc::Track* t : kept)
      if (std::binary_search(to->begin(), to->end(), t->id.value)) return false;
  }
  auto sameChildren = [](const doc::Track& a, const doc::Track& b) {
    return std::equal(a.children.begin(), a.children.end(), b.children.begin(), b.children.end(),
                      [](const doc::TrackPtr& x, const doc::TrackPtr& y) { return x->id == y->id; });
  };
  auto keptId = [&](doc::TrackId id) {
    return std::any_of(kept.begin(), kept.end(), [&](const doc::Track* t) { return t->id == id; });
  };
  for (const doc::Track* t : kept) {  // the same object, or one that differs in what is cleared (its fader, its name)
    const doc::Track* n = now(t);
    if (n == t) continue;
    if (n == nullptr || !sameChildren(*n, *t)) return false;
    const auto a = normalTrack(*t, true, false, keptId), b = normalTrack(*n, true, false, keptId);
    a->children.clear();
    b->children.clear();
    if (!(*a == *b)) return false;
  }
  // An ancestor is another object after any edit below it: what the document takes from it (and its children's order).
  for (const doc::Track* t : parents) {
    const doc::Track* n = now(t);
    if (n == t) continue;
    if (n == nullptr || n->kind != t->kind || n->active != t->active || !(n->tuning == t->tuning) || !(n->groove == t->groove) ||
        !sameChildren(*n, *t))
      return false;
  }
  if (p.tracks != q.tracks) {  // (the same top-level tracks in the same order)
    if (p.tracks.size() != q.tracks.size() || p.returns.size() != q.returns.size()) return false;
    for (size_t i = 0; i < p.tracks.size(); ++i)
      if (p.tracks[i]->id != q.tracks[i]->id) return false;
  }
  for (const doc::Track*& t : kept) t = now(t);
  for (const doc::Track*& t : parents) t = now(t);
  from = s;
  return true;
}

std::optional<doc::Project> freezeDocument(const doc::Project& p, doc::TrackId id) {
  return freezeDocument(p, id, FreezeIndex(p), nullptr);
}

std::optional<doc::Project> freezeDocument(const doc::Project& p, doc::TrackId id, const FreezeIndex& ix,
                                           FreezeSource* source) {
  const doc::Track* f = doc::findTrackPtr(p, id);
  if (f == nullptr || !frozenable(*f)) return std::nullopt;
  const std::unordered_map<uint32_t, const doc::Track*>& parent = ix.parent;
  const std::vector<const doc::Track*>& all = ix.all;
  // Where a track's output goes (the master's: nowhere).
  auto outputOf = [&](const doc::Track& c) -> const doc::Track* {
    if (c.kind == doc::TrackKind::Master) return nullptr;
    switch (c.mixer.output.kind) {
      case doc::OutputKind::Default: {
        const auto it = parent.find(c.id.value);
        const doc::Track* up = it != parent.end() ? it->second : nullptr;
        return up != nullptr ? up : p.master.get();
      }
      case doc::OutputKind::Master: return p.master.get();
      case doc::OutputKind::Track: return doc::findTrackPtr(p, c.mixer.output.track);
      case doc::OutputKind::None: return nullptr;
    }
    return nullptr;
  };
  // What reaches sum S: its output (a group, the master) or a stored send (a return).
  auto reaches = [&](const doc::Track& c, const doc::Track& s) {
    if (outputOf(c) == &s) return true;
    if (s.kind != doc::TrackKind::Return) return false;
    return std::any_of(c.mixer.sends.begin(), c.mixer.sends.end(), [&](const doc::Send& x) { return x.target == s.id; });
  };
  // The tracks whose blocks (or source) feed F's blocks through cables, transitively (`keep`); a sum's source brings its
  // contributors with their mixers (`full`; H3). FZ.5: so does a Return X block (its return's sum), and an Audio In that
  // hears a track after its mixer brings that track with it.
  std::set<uint32_t> keep{id.value}, full, sums;
  std::vector<const doc::Track*> todo{f};
  auto addSum = [&](const doc::Track& s) {
    std::vector<const doc::Track*> stack{&s};
    while (!stack.empty()) {
      const doc::Track* x = stack.back();
      stack.pop_back();
      if (!sums.insert(x->id.value).second) continue;
      todo.push_back(x);  // (again: the Send X blocks into it now count)
      for (const doc::Track* c : all) {
        if (c == x || !reaches(*c, *x)) continue;
        keep.insert(c->id.value);
        if (full.insert(c->id.value).second) todo.push_back(c);  // (again: its mixer's cables now count)
        if (sumTrack(*c)) stack.push_back(c);
      }
    }
  };
  while (!todo.empty()) {
    const doc::Track* t = todo.back();
    todo.pop_back();
    const bool mixerCounts = full.count(t->id.value) != 0;  // a contributor's mixer input reaches F
    for (const doc::Wire* wp : ix.into(t)) {
      const doc::Wire& w = *wp;
      if (w.bus ? sums.count(t->id.value) == 0 : w.toRecordInput() ? !hearsCable(*t) : w.toMixer() && !mixerCounts) continue;
      const doc::Track* s = ix.sourceOf(w);
      if (s == nullptr) continue;
      if (keep.insert(s->id.value).second) todo.push_back(s);
      if (w.fromMixerOut() && full.insert(s->id.value).second) todo.push_back(s);  // its mixer is heard
      if ((w.fromNoteSource() || w.fromMixerOut()) && sumTrack(*s)) addSum(*s);
    }
  }
  auto kept = [&](const doc::Track* t) { return t != nullptr && keep.count(t->id.value) != 0; };
  auto keptId = [&](doc::TrackId t) { return keep.count(t.value) != 0; };
  auto isFull = [&](const doc::Track& t) { return full.count(t.id.value) != 0; };
  if (source != nullptr) {
    source->sums = !sums.empty() || !full.empty();
    source->kept.clear();
    source->parents.clear();
    source->lanes.clear();
    for (const doc::LanePtr* l : ix.slotLanes) source->lanes.push_back(l->get());
    std::set<const doc::Track*> up;
    for (const doc::Track* t : all)
      if (kept(t)) {
        source->kept.push_back(t);
        // (its return may be off now: nothing else here would tell when it comes on)
        for (const doc::DevicePtr& d : t->devices) source->sums = source->sums || doc::isBusReturnDevice(*d);
        for (const doc::Track* x = parent.at(t->id.value); x != nullptr && !kept(x) && up.insert(x).second; x = parent.at(x->id.value))
          source->parents.push_back(x);
      }
  }

  doc::Project q;
  q.timeline = p.timeline;
  q.loopOversample = p.loopOversample;  // AF.0: what a feedback loop runs at (it was rendered at the default)
  q.locators = std::make_shared<const doc::LocatorList>();
  // AF.0: only the tunings and the grooves that the kept tracks and their clips resolve to (Inherit: through the
  // ancestors to the project's default tuning / the Master groove; a groove that is off counts as none). A kept track
  // names the resolved one itself, so what it no longer reads (an ancestor's assignment, the project's default) is out.
  std::set<uint32_t> tunings, grooves;
  auto tuningOf = [&](const doc::Track& t) {
    for (const doc::Track* x = &t; x != nullptr; x = parent.at(x->id.value))
      if (x->tuning.mode == doc::TuningMode::Main) return x->tuning.main;
    return p.defaultTuning;
  };
  auto assign = [&](doc::Track& n, const doc::Track& t) {
    bool own = t.kind == doc::TrackKind::Midi;  // the track's tuning is read
    auto clips = [&](const std::vector<doc::ClipSlot>& v) {
      for (const doc::ClipSlot& c : v) {
        if (c.audio && !readsTuning(*c.audio)) continue;
        const doc::TuningAssignment& a = c.audio ? c.audio->tuning : c.clip->tuning;
        if (a.mode == doc::TuningMode::Main) tunings.insert(a.main.value);
        else own = true;
      }
    };
    clips(n.clips);
    for (const doc::TakeLanePtr& l : n.takes) clips(l->clips);
    n.tuning = {};
    if (own) {
      n.tuning = doc::TuningAssignment::mainTuning(tuningOf(t));
      tunings.insert(n.tuning.main.value);
    }
    const doc::GrooveSlot* g = doc::trackGroove(p, t.id);
    const bool plays = g != nullptr && g->enabled && !g->sections.empty();
    n.groove = plays ? doc::GrooveAssignment::mainGroove(g->id) : doc::GrooveAssignment::off();
    if (plays) grooves.insert(g->id.value);
  };
  // A kept track keeps its content; an ancestor of one is an empty container; everything else goes.
  std::function<bool(const doc::Track&)> anyKept = [&](const doc::Track& t) {
    if (kept(&t)) return true;
    return std::any_of(t.children.begin(), t.children.end(), [&](const doc::TrackPtr& c) { return anyKept(*c); });
  };
  std::function<doc::TrackPtr(const doc::Track&)> copy = [&](const doc::Track& t) -> doc::TrackPtr {
    auto n = normalTrack(t, kept(&t), isFull(t), keptId);
    if (kept(&t)) assign(*n, t);
    n->children.clear();
    for (const doc::TrackPtr& c : t.children)
      if (anyKept(*c)) n->children.push_back(copy(*c));
    return n;
  };
  for (const doc::TrackPtr& t : p.tracks)
    if (anyKept(*t)) q.tracks.push_back(copy(*t));
  for (const doc::TrackPtr& t : p.returns)
    if (kept(t.get())) q.returns.push_back(copy(*t));
  if (p.master) {
    auto m = normalTrack(*p.master, kept(p.master.get()), isFull(*p.master), keptId);
    if (kept(p.master.get())) assign(*m, *p.master);
    // The lanes of the kept tunings and grooves, wherever they live.
    for (const doc::LanePtr* l : ix.slotLanes)
      if ((doc::isGrooveParamKind((*l)->param.kind) ? grooves : tunings).count((*l)->param.owner) != 0) m->lanes.push_back(*l);
    q.master = std::move(m);
  }
  auto slots = [](const auto& list, const std::set<uint32_t>& used) {
    auto v = std::make_shared<std::remove_const_t<typename std::decay_t<decltype(list)>::element_type>>();
    if (list)
      for (const auto& s : *list)
        if (used.count(s->id.value) != 0) v->push_back(s);
    return v;
  };
  auto tuningList = slots(p.tunings, tunings);
  if (tuningList->empty()) tuningList->push_back(std::make_shared<const doc::TuningSlot>(doc::TuningSlot{doc::TuningId{1}, {}, {}, {}}));
  q.defaultTuning = tuningList->front()->id;  // (a project has one; no kept track inherits it)
  q.tunings = std::move(tuningList);
  auto grooveList = slots(p.grooves, grooves);
  if (grooves.count(doc::kMasterGrooveId.value) == 0) {  // (likewise; sorted by id: it is the largest)
    doc::GrooveSlot none;
    none.id = doc::kMasterGrooveId;
    none.enabled = false;
    grooveList->push_back(std::make_shared<const doc::GrooveSlot>(std::move(none)));
  }
  q.grooves = std::move(grooveList);
  // The samples the kept tracks' clips play.
  std::set<uint32_t> used;
  doc::forEachTrack(q, [&](const doc::Track& t, const doc::Track*) {
    auto add = [&](const std::vector<doc::ClipSlot>& clips) {
      for (const doc::ClipSlot& c : clips)
        if (c.audio) used.insert(c.audio->sample.value);
    };
    add(t.clips);
    for (const doc::TakeLanePtr& l : t.takes) add(l->clips);
    std::vector<uint32_t> metas;  // SM.2: the samples its Samplers play
    for (const doc::DevicePtr& d : t.devices) doc::metaSamplesOf(*d, metas);
    used.insert(metas.begin(), metas.end());
  });
  if (!used.empty()) {
    auto s = std::make_shared<doc::SampleList>();
    for (const doc::SampleRef& r : doc::samplesOf(p))
      if (used.count(r.id.value) != 0) {
        s->push_back(r);
        s->back().displayName.clear();
      }
    q.samples = std::move(s);
  }
  // The cables: into a kept track's blocks from a kept track, a kept track's own cables into its mixer, and (H3) the
  // cables into a contributor's mixer. A cable into F's mixer from another track is not F's own contribution (it stays
  // live in playback) unless F is a contributor.
  std::vector<const doc::Wire*> in;
  for (const doc::Track* t : all)
    if (kept(t))  // (the bus blocks' cables are the lowering's to make: the blocks are here)
      std::copy_if(ix.into(t).begin(), ix.into(t).end(), std::back_inserter(in), [&](const doc::Wire* w) { return ix.stored(w); });
  std::stable_sort(in.begin(), in.end(), [](const doc::Wire* a, const doc::Wire* b) { return a->id < b->id; });  // document order (by id)
  if (!in.empty()) {
    std::vector<doc::Wire> w2;
    for (const doc::Wire* wp : in) {
      const doc::Wire& w = *wp;
      const doc::Track* s = ix.sourceOf(w);
      const doc::Track* t = ix.targetOf(w);
      if (!kept(s)) continue;
      if (w.toRecordInput() ? hearsCable(*t) : !w.toMixer() || s == t || isFull(*t)) {
        w2.push_back(w);
        w2.back().tap.reset();  // view only
        w2.back().route.clear();
      }
    }
    if (!w2.empty()) q.wires = std::make_shared<const doc::WireList>(std::move(w2));
  }
  return q;
}

bool sameRenderDocument(const doc::Project& a, const doc::Project& b) {
  if (&a == &b) return true;
  if (!sameTracks(a.tracks, b.tracks) || !sameTracks(a.returns, b.returns) || !sameTrack(a.master, b.master)) return false;
  auto x = std::make_shared<doc::Project>(a), y = std::make_shared<doc::Project>(b);
  y->tracks = x->tracks;  // (compared above)
  y->returns = x->returns;
  y->master = x->master;
  auto lists = [](auto& l, auto& m) {
    if (l == m || !l || !m) return;
    auto v = *l, w = *m;
    meetLists(v, w);
    l = std::make_shared<const std::decay_t<decltype(v)>>(std::move(v));
    m = std::make_shared<const std::decay_t<decltype(w)>>(std::move(w));
  };
  lists(x->tunings, y->tunings);
  lists(x->grooves, y->grooves);
  return *x == *y;
}

Ticks renderEnd(const doc::Project& q) {
  Ticks to = kPpq;
  const doc::RegionWarps grooves(q);
  doc::forEachTrack(q, [&](const doc::Track& t, const doc::Track*) {
    for (const doc::ClipSlot& c : doc::playedClips(t))
      if (c.active()) to = std::max(to, doc::playedEnd(grooves.noteWarp(t.id), c));
  });
  return to;
}

Result<FreezePlan> planDocument(doc::Snapshot given, double rate, const std::string& projectDir) {
  if (!given) return freezeError("no render document");
  doc::Snapshot q = heardDocument(*given);
  FreezePlan plan;
  bool live = false;
  doc::forEachTrack(*q, [&](const doc::Track& t, const doc::Track*) { live = live || hearsLiveInput(t); });
  if (live)  // FZ.5: it would be rendered as silence
    return freezeError("it hears a live input (Ext. In, monitored): that cannot be rendered. Set Monitor to Off, or disarm the track");
  plan.to = renderEnd(*q);
  auto text = doc::serializeProject(*q);
  if (!text) return text.error();
  plan.key.rate = static_cast<uint32_t>(std::lround(rate));
  plan.key.engine = jit::binaryHash();
  plan.key.content = fnv(*text);
  const json j = json::parse(*text, nullptr, false);
  if (j.is_object()) {
    if (j.contains("timeline")) plan.key.tempo = fnv(j["timeline"].dump());
    if (j.contains("tunings")) plan.key.tunings = fnv(j["tunings"].dump());
  }
  // L7: the sample files as they are on disk now (size, last write time; 0 for a missing one).
  uint64_t h = 1469598103934665603ull;
  for (const doc::SampleRef& r : doc::samplesOf(*q)) {
    const std::string at = doc::isAbsoluteSamplePath(r.path) ? r.path : doc::absoluteSamplePath(r.path, projectDir);
    std::error_code sec, tec;
    const uint64_t size = fs::file_size(pathFromUtf8(at), sec);
    const auto stamp = fs::last_write_time(pathFromUtf8(at), tec);
    const uint64_t t = tec ? 0 : static_cast<uint64_t>(stamp.time_since_epoch().count());
    for (const uint64_t v : {static_cast<uint64_t>(r.id.value), sec ? uint64_t{0} : size, t})
      for (int b = 0; b < 8; ++b) {
        h ^= (v >> (8 * b)) & 0xFFu;
        h *= 1099511628211ull;
      }
  }
  plan.key.samples = doc::samplesOf(*q).empty() ? 0 : h;
  plan.project = std::move(q);
  return plan;
}

Result<FreezePlan> planFreeze(const doc::Project& p, doc::TrackId track, double rate) {
  std::optional<doc::Project> q = freezeDocument(p, track);
  if (!q) return freezeError("track " + std::to_string(track.value) + " is not an active MIDI or audio track");
  return planDocument(std::make_shared<const doc::Project>(std::move(*q)), rate);
}

// ---- The render core ----------------------------------------------------------------------------------------------

namespace {
std::vector<doc::DeviceId> pluginsOf(const doc::Project& p) {
  std::vector<doc::DeviceId> ids;
  doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track&) {
    if (d.plugin) ids.push_back(d.id);
  });
  return ids;
}
bool hasPlugins(const doc::Project& p) {  // VP.5: a render document with plugin devices (their states matter)
  bool any = false;
  doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track&) { any = any || doc::isPluginDevice(d); });
  return any;
}
}  // namespace

Result<OwnRender> renderTrackOwn(const OwnRenderRequest& rq) {
  if (!rq.project) return freezeError("no document");
  if (rq.to <= rq.from) return freezeError("empty range");
  if (rq.file.empty()) return freezeError("no file");
  auto report = [&](float f) {
    if (rq.progress != nullptr) rq.progress->store(f, std::memory_order_relaxed);
  };
  report(0.0f);
  auto link = makeOfflineLink(rq.project, rq.rate, rq.projectDir, rq.chanceSeed, rq.jit, {rq.track},
                              OfflinePlugins{rq.pluginStates, rq.pluginMainThread});  // VP.5 (Q332)
  if (!link) return link.error();
  const engine::ProjectProgram* program = (*link)->engine().program();
  const std::string busKey = std::to_string(rq.track.value) + ":own";
  uint32_t bus = engine::kNoBus;
  if (program != nullptr)
    for (uint32_t b = 0; b < program->layout().busKey.size(); ++b)
      if (program->layout().busKey[b] == busKey) bus = b;
  if (bus == engine::kNoBus) return freezeError("track " + std::to_string(rq.track.value) + " has no own bus");
  fs::path part = rq.file;
  part += ".part";
  OwnSink sink(part);
  PassSpec spec;
  spec.from = rq.from;
  spec.to = rq.to;
  spec.tailMaxSeconds = rq.tailMaxSeconds;
  spec.targets.push_back(PassTarget{bus, &sink});
  spec.cancel = rq.cancel;
  if (rq.progress != nullptr)
    spec.progress = [&](uint64_t done, uint64_t total) {
      report(total > 0 ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 0.0f);
    };
  auto r = renderPass(**link, *rq.project, spec);
  link->reset();  // the private link's compile memory goes before the file work
  if (!r || r->cancelled) {
    removeQuietly(part);
    if (!r) return r.error();
    OwnRender out;
    out.cancelled = true;
    return out;
  }
  std::error_code ec;
  fs::rename(part, rq.file, ec);
  if (ec) {
    removeQuietly(part);
    return freezeError("cannot write " + utf8Of(rq.file) + ": " + ec.message());
  }
  OwnRender out;
  out.frames = r->targets.at(0).frames;
  out.peak = r->targets.at(0).peak;
  out.channels = sink.channels;
  report(1.0f);
  return out;
}

// ---- AF.2: a sleeping track's render --------------------------------------------------------------------------------

namespace {
// One lap after the other into two raw files in turn, each compared with the one before in windows of 50 ms.
class LapSink final : public engine::AudioSink {
public:
  LapSink(const fs::path& a, const fs::path& b, uint64_t lap, uint32_t window) : lap_(lap), window_(window) {
    path[0] = a;
    path[1] = b;
  }
  Status begin(uint32_t ch, uint32_t, uint64_t) override {
    channels = ch;
    return open();
  }
  Status write(const float* const* x, uint32_t frames) override {
    for (uint32_t done = 0; done < frames && !settled;) {
      const auto n = static_cast<uint32_t>(std::min<uint64_t>(frames - done, std::min<uint64_t>(lap_ - pos_, window_ - inWindow_)));
      now_.resize(static_cast<size_t>(n) * channels);
      for (uint32_t f = 0; f < n; ++f)
        for (uint32_t c = 0; c < channels; ++c) now_[static_cast<size_t>(f) * channels + c] = x[c][done + f];
      const auto bytes = static_cast<std::streamsize>(now_.size() * sizeof(float));
      out_.write(reinterpret_cast<const char*>(now_.data()), bytes);
      if (!out_) return freezeError("cannot write " + utf8Of(path[laps & 1]));
      if (laps != 0) {
        before_.resize(now_.size());
        in_.read(reinterpret_cast<char*>(before_.data()), bytes);
        if (!in_) return freezeError("cannot read " + utf8Of(path[(laps + 1) & 1]));
        for (size_t i = 0; i < now_.size(); ++i) {
          const double a = now_[i], b = before_[i];
          aa_ += a * a;
          bb_ += b * b;
          ee_ += (a - b) * (a - b);
        }
      }
      for (const float v : now_) peak = std::max(peak, std::fabs(v));
      finite_ = finite_ && std::isfinite(peak);
      done += n;
      pos_ += n;
      inWindow_ += n;
      if (inWindow_ == window_ || pos_ == lap_) endWindow();
      if (pos_ == lap_)
        if (Status s = endLap(); !s) return s;
    }
    return Ok{};
  }
  Status end() override { return Ok{}; }
  void close() {
    out_.close();
    in_.close();
  }
  const fs::path& last() const { return path[(laps + 1) & 1]; }  // the lap finished last

  fs::path path[2];
  uint32_t channels = 0, laps = 0;  // finished
  bool settled = false, any = false;  // any: the second lap whatever it is
  double worstDb = -300.0;          // of the last finished lap against the one before: its worst window
  double lapDb = -300.0;            // CP.10: and all of it
  float peak = 0.0f;                // of the running lap (of the last one, once settled)

private:
  Status open() {
    close();
    out_.open(path[laps & 1], std::ios::binary | std::ios::trunc);
    if (!out_) return freezeError("cannot write " + utf8Of(path[laps & 1]));
    if (laps != 0) {
      in_.open(path[(laps + 1) & 1], std::ios::binary);
      if (!in_) return freezeError("cannot read " + utf8Of(path[(laps + 1) & 1]));
    }
    return Ok{};
  }
  void endWindow() {
    // (the floor: -110 dBFS, as the understudy's: below it nothing is left to agree on)
    const double n = static_cast<double>(inWindow_) * channels;
    if (ee_ > engine::kSleepFloorPower * n) {
      worst_ = std::max(worst_, ee_ / std::max(aa_, bb_));
      lapE_ += ee_;
    }
    lapA_ += aa_;
    lapB_ += bb_;
    aa_ = bb_ = ee_ = 0.0;
    inWindow_ = 0;
  }
  Status endLap() {
    out_.flush();
    if (!out_) return freezeError("cannot write " + utf8Of(path[laps & 1]));
    if (laps != 0) {
      const auto db = [](double power) { return 10.0 * std::log10(std::max(power, 1e-30)); };
      worstDb = db(worst_);
      lapDb = db(lapE_ > 0.0 ? lapE_ / std::max(lapA_, lapB_) : 0.0);
      settled = finite_ && (any || (lapDb <= kSleepAgreeDb && worstDb <= kSleepAgreeWorstDb));
    }
    ++laps;
    worst_ = lapA_ = lapB_ = lapE_ = 0.0;
    pos_ = 0;
    if (settled) {
      close();
      return Ok{};
    }
    peak = 0.0f;
    return open();
  }
  std::ofstream out_;
  std::ifstream in_;
  uint64_t lap_, pos_ = 0;
  uint32_t window_, inWindow_ = 0;
  std::vector<float> now_, before_;
  double aa_ = 0.0, bb_ = 0.0, ee_ = 0.0;                      // of the running window: both laps' energy, their difference's
  double worst_ = 0.0, lapA_ = 0.0, lapB_ = 0.0, lapE_ = 0.0;  // of the running lap: the worst window's share, the three sums
  bool finite_ = true;
};

// The main sink of a lap render: stops it once the laps agree or it is cancelled, and stands still while it is held.
class LapGate final : public engine::AudioSink {
public:
  LapSink* laps = nullptr;
  const std::atomic<bool>* cancel = nullptr;
  const std::function<bool()>* pause = nullptr;
  std::atomic<float>* progress = nullptr;
  uint64_t total = 1, done = 0;
  bool stopped = false;
  Status begin(uint32_t, uint32_t, uint64_t) override { return Ok{}; }
  Status write(const float* const*, uint32_t frames) override {
    done += frames;
    if (progress != nullptr) progress->store(static_cast<float>(static_cast<double>(done) / static_cast<double>(total)), std::memory_order_relaxed);
    if (*pause && (*pause)()) stopped = true;
    if (cancel != nullptr && cancel->load(std::memory_order_relaxed)) stopped = true;
    if (stopped || laps->settled) return Error{ErrorCode::Unknown, "lap render stopped", {}};
    return Ok{};
  }
  Status end() override { return Ok{}; }
};
}  // namespace

Result<OwnRender> renderTrackAsHeard(const OwnRenderRequest& rq, bool loop, bool unheard, SleepRenderStats* stats,
                                     const std::function<bool()>& pause) {
  if (!rq.project) return freezeError("no document");
  if (rq.to <= rq.from) return freezeError("empty range");
  if (rq.file.empty()) return freezeError("no file");
  SleepRenderStats st;
  auto link = makeOfflineLink(rq.project, rq.rate, rq.projectDir, rq.chanceSeed, rq.jit, {rq.track}, {});
  if (!link) return link.error();
  const engine::ProjectProgram* program = (*link)->engine().program();
  const std::string busKey = std::to_string(rq.track.value) + ":own";
  uint32_t bus = engine::kNoBus;
  if (program != nullptr)
    for (uint32_t b = 0; b < program->layout().busKey.size(); ++b)
      if (program->layout().busKey[b] == busKey) bus = b;
  if (bus == engine::kNoBus) return freezeError("track " + std::to_string(rq.track.value) + " has no own bus");
  fs::path part = rq.file;
  part += ".part";
  auto rename = [&]() -> Status {
    std::error_code ec;
    fs::rename(part, rq.file, ec);
    if (!ec) return Ok{};
    removeQuietly(part);
    return freezeError("cannot write " + utf8Of(rq.file) + ": " + ec.message());
  };
  OwnRender out;
  if (!loop) {
    OwnSink sink(part);
    PassSpec spec;
    std::atomic<bool> stop{false};
    spec.from = rq.from;
    spec.to = rq.to;
    spec.tailMaxSeconds = rq.tailMaxSeconds;
    spec.untrimmed = true;
    spec.targets.push_back(PassTarget{bus, &sink});
    spec.cancel = &stop;
    spec.progress = [&](uint64_t done, uint64_t total) {  // (called before each look at `cancel`)
      if ((pause && pause()) || (rq.cancel != nullptr && rq.cancel->load(std::memory_order_relaxed))) stop.store(true, std::memory_order_relaxed);
      if (rq.progress != nullptr)
        rq.progress->store(static_cast<float>(static_cast<double>(done) / static_cast<double>(std::max<uint64_t>(total, 1))), std::memory_order_relaxed);
    };
    auto r = renderPass(**link, *rq.project, spec);
    link->reset();
    if (!r || r->cancelled) {
      removeQuietly(part);
      if (!r) return r.error();
      out.cancelled = true;
      return out;
    }
    if (Status s = rename(); !s) return s.error();
    out.frames = r->targets.at(0).frames;
    out.peak = r->targets.at(0).peak;
    out.channels = sink.channels;
    st.seconds = static_cast<double>(out.frames) / rq.rate;
    st.laps = 1;
    if (stats != nullptr) *stats = st;
    return out;
  }
  const TempoMap& tempo = rq.project->timeline->tempoMap;
  const int64_t lap = tempo.ticksToSamples(rq.to, rq.rate) - tempo.ticksToSamples(rq.from, rq.rate);
  if (lap <= 0) return freezeError("empty range");
  (*link)->setLoop(views::TransportLoop{rq.from, rq.to, true});
  if (auto s = (*link)->settleOffline(rq.from, kSettleMinSeconds, kSettleMaxSeconds); !s) return s.error();
  const auto most = std::max<uint64_t>(kSleepLapsMin, static_cast<uint64_t>(kSleepLapSeconds * rq.rate / static_cast<double>(lap)));
  fs::path a = rq.file, b = rq.file;
  a += ".a.part";
  b += ".b.part";
  LapSink laps(a, b, static_cast<uint64_t>(lap), static_cast<uint32_t>(std::max(1.0, engine::kSleepWindowSeconds * rq.rate)));
  laps.any = unheard;
  auto finally = [&] {
    laps.close();
    removeQuietly(a);
    removeQuietly(b);
  };
  LapGate gate;
  gate.laps = &laps;
  gate.cancel = rq.cancel;
  gate.pause = &pause;
  gate.progress = rq.progress;
  gate.total = most * static_cast<uint64_t>(lap);
  engine::BusCapture capture;
  capture.buses = {bus};
  capture.sinks = {&laps};
  auto r = (*link)->renderOffline(rq.from, gate.total, gate, 0, &capture);
  link->reset();
  st.laps = laps.laps;
  st.differenceDb = laps.worstDb;
  st.lapDb = laps.lapDb;
  st.seconds = static_cast<double>(gate.done) / rq.rate;
  st.unsettled = !laps.settled && !gate.stopped && r.ok();
  if (stats != nullptr) *stats = st;
  if (gate.stopped) {
    finally();
    out.cancelled = true;
    return out;
  }
  if (!laps.settled) {
    finally();
    if (!r) return r.error();
    char db[32];
    std::snprintf(db, sizeof(db), "%.0f dB", laps.worstDb > kSleepAgreeWorstDb ? laps.worstDb : laps.lapDb);
    return freezeError("its loop sounds different every time around (after " + std::to_string(laps.laps) + " rounds the last two still differ by " + db + ")");
  }
  // The settled lap → the WAV.
  Status written = [&]() -> Status {
    media::WavWriter w;
    w.enableRf64(longWavLimit());
    if (Status s = w.open(part, laps.channels, static_cast<uint32_t>(std::lround(rq.rate))); !s) return s;
    std::ifstream in(laps.last(), std::ios::binary);
    constexpr uint32_t kChunk = 16384;
    std::vector<float> x(static_cast<size_t>(kChunk) * laps.channels), split(x.size());
    std::vector<const float*> ptr(laps.channels);
    for (uint32_t c = 0; c < laps.channels; ++c) ptr[c] = split.data() + static_cast<size_t>(c) * kChunk;
    for (int64_t at = 0; at < lap;) {
      const auto n = static_cast<uint32_t>(std::min<int64_t>(kChunk, lap - at));
      in.read(reinterpret_cast<char*>(x.data()), static_cast<std::streamsize>(sizeof(float) * n * laps.channels));
      if (!in) return freezeError("cannot read " + utf8Of(laps.last()));
      for (uint32_t f = 0; f < n; ++f)
        for (uint32_t c = 0; c < laps.channels; ++c) split[static_cast<size_t>(c) * kChunk + f] = x[static_cast<size_t>(f) * laps.channels + c];
      if (Status s = w.write(ptr.data(), n); !s) return s;
      at += n;
    }
    return w.close();
  }();
  finally();
  if (written) written = rename();
  else removeQuietly(part);
  if (!written) return written.error();
  out.frames = static_cast<uint64_t>(lap);
  out.channels = laps.channels;
  out.peak = laps.peak;
  return out;
}

// ---- The service -------------------------------------------------------------------------------------------------

FreezeService::FreezeService(Options o) : opt_(std::move(o)) {
  if (!opt_.sleepUsers) opt_.sleepUsers = std::make_shared<SleepFolderUsers>();
  std::lock_guard lock(opt_.sleepUsers->folder);
  opt_.sleepUsers->services.push_back(this);
}

FreezeService::~FreezeService() {
  {
    std::lock_guard lock(mutex_);
    quit_ = true;
    for (const auto& j : jobs_) j->cancel.store(true, std::memory_order_relaxed);
    if (running_) running_->cancel.store(true, std::memory_order_relaxed);
  }
  cv_.notify_all();
  // VP.5: a render may wait for the main thread (its plugin calls): drain until the service thread is gone.
  if (worker_.joinable() && opt_.pluginMainThread != nullptr && opt_.pluginMainThread->onOwnerThread())
    opt_.pluginMainThread->drainWhile([&] { return !workerDone_.load(std::memory_order_acquire); });
  if (worker_.joinable()) worker_.join();
  std::lock_guard lock(opt_.sleepUsers->folder);  // TB.5
  std::erase(opt_.sleepUsers->services, this);
}

bool FreezeService::usedByAny(const std::string& path) const {
  if (opt_.sleepUsers->writing.count(path) != 0) return true;
  for (const FreezeService* s : opt_.sleepUsers->services) {
    std::lock_guard lock(s->mutex_);
    if (s->fileInUse(path)) return true;
  }
  return false;
}

bool FreezeService::fileInUse(const std::string& path) const {  // mutex_ held
  for (const auto& [id, e] : entries_)
    if (e.file && e.file->path == path) return true;
  for (const auto& [id, e] : sleeps_)  // AF.2
    if (e.path == path) return true;
  for (const std::shared_ptr<Job>& j : sleepResults_)  // (about to be)
    if (j->path == path) return true;
  return false;
}

void FreezeService::dropJob(Entry& e) {  // mutex_ held
  if (!e.job) return;
  e.job->cancel.store(true, std::memory_order_relaxed);
  const auto it = std::find(jobs_.begin(), jobs_.end(), e.job);
  if (it != jobs_.end()) {
    jobs_.erase(it);
    ++stats_.cancelled;
  }
  e.job.reset();
  cv_.notify_all();
}

void FreezeService::queue(Entry& e, doc::TrackId id, const std::string& projectDir, double delay) {  // mutex_ held
  dropJob(e);
  auto job = std::make_shared<Job>();
  job->track = id;
  job->plan.project = e.doc;
  job->rate = e.rate;
  job->dir = e.dir;
  job->projectDir = projectDir;
  job->due = nowSeconds() + delay;
  jobs_.push_back(job);
  e.job = std::move(job);
  if (!worker_.joinable()) worker_ = std::thread([this] { workerMain(); });
  cv_.notify_all();
}

void FreezeService::plan(Entry& e, const doc::Snapshot& s, const FreezeIndex& ix, const doc::Track& t, const std::string& cacheDir,
                         const std::string& projectDir, bool fresh) {  // mutex_ held
  const fs::path dir = pathFromUtf8(cacheDir) / "cache" / "freeze";
  const uint32_t rate = static_cast<uint32_t>(std::lround(opt_.rate));
  if (!fresh && e.doc && e.rate == rate && dir == e.dir && e.source.unchangedIn(s, ix)) return;
  FreezeSource source;
  source.from = s;
  std::optional<doc::Project> d = freezeDocument(*s, t.id, ix, &source);
  if (!d) return;
  ++stats_.compared;
  e.source = std::move(source);
  // The cheap compare (H3): the same render document (shared subtrees compare by address), rate and folder: nothing to do.
  const bool sameDoc = !fresh && e.doc && e.rate == rate && sameRenderDocument(*e.doc, *d);
  if (sameDoc && dir == e.dir) return;
  ++stats_.synced;
  if (!sameDoc) {
    e.doc = std::make_shared<const doc::Project>(std::move(*d));
    e.rate = rate;
  }
  e.dir = dir;
  e.projectDir = projectDir;
  e.error.clear();
  if (e.file) {
    // An undo back to what the render was made from plays it again; any other change makes it stale (live).
    const bool rendered = !e.pluginsMoved && e.fileDoc && e.fileKey.rate == rate && sameRenderDocument(*e.fileDoc, *e.doc);
    e.file->current = rendered;
    if (rendered && pathFromUtf8(e.file->path).parent_path() == dir) {
      dropJob(e);
      return;
    }
  }
  queue(e, t.id, projectDir, fresh || sameDoc ? 0.0 : kFreezeDebounceSeconds);
}

bool FreezeService::sync(const doc::Snapshot& s, const std::string& cacheDir, const std::string& projectDir,
                         bool reset) {
  if (!s) return false;
  std::lock_guard lock(mutex_);
  synced_ = s;
  syncedDir_ = cacheDir;
  if (unused_ && unused_->docs.back() != s) unused_->docs.push_back(s);
  auto fingerprint = [&] {  // what the link publishes: each track's file and whether it is current
    std::vector<std::tuple<uint32_t, std::string, bool>> f;
    for (const auto& [id, e] : entries_)
      if (e.file) f.emplace_back(id, e.file->path, e.file->current);
    return f;
  };
  const auto before = fingerprint();
  const uint64_t syncedBefore = stats_.synced;
  if (reset) {
    for (auto& [id, e] : entries_) {
      dropJob(e);
      if (e.file) superseded_.push_back(e.file->path);
    }
    entries_.clear();
  }
  std::set<uint32_t> seen;
  std::optional<FreezeIndex> index;
  doc::forEachTrack(*s, [&](const doc::Track& t, const doc::Track*) {
    if (!t.frozen || !frozenable(t)) return;
    seen.insert(t.id.value);
    auto it = entries_.find(t.id.value);
    const bool fresh = it == entries_.end();
    if (fresh) it = entries_.emplace(t.id.value, Entry{}).first;
    if (!index) index.emplace(*s);
    plan(it->second, s, *index, t, cacheDir, projectDir, fresh);
  });
  for (auto it = entries_.begin(); it != entries_.end();) {
    if (seen.count(it->first) != 0) {
      ++it;
      continue;
    }
    dropJob(it->second);
    if (it->second.file) superseded_.push_back(it->second.file->path);
    it = entries_.erase(it);
  }
  const bool changed = fingerprint() != before;
  if (changed || reset || stats_.synced != syncedBefore) bump();
  return changed;
}

void FreezeService::trimUnused(const std::string& projectDir) {
  std::lock_guard lock(mutex_);
  if (!synced_ || projectDir.empty()) return;
  unused_ = Unused{projectDir, {synced_}};
  if (!worker_.joinable()) worker_ = std::thread([this] { workerMain(); });
  cv_.notify_all();
}

bool FreezeService::anotherServiceIn(const fs::path& dir) const {
  std::vector<std::string> others;
  {
    std::lock_guard folder(opt_.sleepUsers->folder);
    for (const FreezeService* s : opt_.sleepUsers->services) {
      if (s == this) continue;
      std::lock_guard lock(s->mutex_);
      if (!s->syncedDir_.empty()) others.push_back(s->syncedDir_);
    }
  }
  for (const std::string& o : others) {
    const fs::path other = pathFromUtf8(o);
    std::error_code ec, sec;
    if (fs::status(other, sec).type() == fs::file_type::not_found) continue;  // (an untitled project's, not made yet)
    if (fs::equivalent(other, dir, ec) || ec) return true;
  }
  return false;
}

void FreezeService::trimUnusedNow(const Unused& u) {
  const fs::path dir = pathFromUtf8(u.projectDir);
  if (anotherServiceIn(dir)) return;
  FreezeCacheRules rules = opt_.unused;
  rules.inUse = [this](uint32_t track) {  // (frozen again meanwhile: its render is looked for after this)
    std::lock_guard lock(mutex_);
    return quit_ || entries_.count(track) != 0;
  };
  uint64_t n = 0;
  try {
    n = trimUnusedRenders(dir, u.docs, rules);
  } catch (const std::exception&) {  // (out of memory, a name that is no text: what is left stays)
  }
  std::lock_guard lock(mutex_);
  stats_.unused += n;
}

bool FreezeService::takeResults() {
  std::vector<std::shared_ptr<Job>> done;
  bool changed = false;
  {
    std::lock_guard lock(mutex_);
    done.swap(results_);
    for (const std::shared_ptr<Job>& job : done) {
      const auto it = entries_.find(job->track.value);
      if (it == entries_.end() || it->second.job != job) {  // superseded meanwhile: a file it rendered is litter
        if (job->ok && pathFromUtf8(job->path).parent_path() == job->dir && !fileInUse(job->path))
          removeQuietly(pathFromUtf8(job->path));
        continue;
      }
      Entry& e = it->second;
      if (!job->done) {  // AF.0: planned with another key (a plugin's state) than the render that plays: live until it ends
        changed |= e.file && e.file->current;
        if (e.file) e.file->current = false;
        continue;
      }
      e.job.reset();
      e.pluginsMoved = job->again;
      if (job->again) queue(e, job->track, e.projectDir, kFreezeDebounceSeconds);
      if (!job->ok) {
        e.error = job->error;
        if (e.file) e.file->current = false;
        changed = true;
        continue;
      }
      std::optional<Render> old = std::move(e.file);
      Render r;
      r.track = job->track;
      r.path = job->path;
      r.frames = job->out.frames;
      r.channels = job->out.channels;
      r.rate = job->plan.key.rate;
      r.clipId = old && old->path == r.path ? old->clipId : nextClip_++;
      r.current = true;
      e.file = std::move(r);
      e.fileKey = job->plan.key;
      e.fileDoc = e.doc;  // (what the job was queued for: its subtrees are the document's own)
      e.error.clear();
      if (old && old->path != e.file->path) {
        superseded_.push_back(old->path);
        // Best effort (a stream the pool still holds keeps it; the next sweep takes it). A file in another folder (the
        // project before a Save As) belongs to that folder's cache.
        if (pathFromUtf8(old->path).parent_path() == e.dir) removeQuietly(pathFromUtf8(old->path));
      }
      changed = true;
    }
  }
  if (!done.empty()) bump();
  return changed;
}

void FreezeService::requestSleepRender(SleepRequest rq) {  // AF.2
  std::lock_guard lock(mutex_);
  SleepEntry& e = sleeps_[rq.track.value];
  if (e.job) {
    e.job->cancel.store(true, std::memory_order_relaxed);
    std::erase(jobs_, e.job);
  }
  auto job = std::make_shared<Job>();
  job->sleep = true;
  job->loop = rq.loop;
  job->unheard = rq.unheard;
  job->from = rq.from;
  job->to = rq.to;
  job->track = rq.track;
  job->plan.project = std::move(rq.document);
  job->rate = static_cast<uint32_t>(std::lround(opt_.rate));
  job->dir = pathFromUtf8(rq.dir);
  job->projectDir = std::move(rq.projectDir);
  job->due = nowSeconds();
  jobs_.push_back(job);
  e.job = std::move(job);
  if (!worker_.joinable()) worker_ = std::thread([this] { workerMain(); });
  cv_.notify_all();
}

void FreezeService::dropSleepRender(doc::TrackId track) {
  std::lock_guard lock(mutex_);
  const auto it = sleeps_.find(track.value);
  if (it == sleeps_.end()) return;
  if (it->second.job) {
    it->second.job->cancel.store(true, std::memory_order_relaxed);
    std::erase(jobs_, it->second.job);
    std::erase(sleepResults_, it->second.job);
  }
  sleeps_.erase(it);
  cv_.notify_all();
}

std::vector<FreezeService::SleepResult> FreezeService::takeSleepResults() {
  std::lock_guard lock(mutex_);
  std::vector<SleepResult> out;
  for (const std::shared_ptr<Job>& job : std::exchange(sleepResults_, {})) {
    const auto it = sleeps_.find(job->track.value);
    if (it == sleeps_.end() || it->second.job != job) continue;  // replaced meanwhile (its file is in the cache)
    it->second.job.reset();
    SleepResult r;
    r.ok = job->ok;
    r.cached = job->cached;
    r.error = job->error;
    r.stats = job->sleepStats;
    r.renderSeconds = job->renderSeconds;
    r.file.track = job->track;
    if (job->ok) {
      r.file.path = job->path;
      r.file.frames = job->out.frames;
      r.file.channels = job->out.channels;
      r.file.rate = job->plan.key.rate;
      r.file.clipId = nextClip_++;
      r.file.current = true;
      it->second.path = job->path;
    }
    out.push_back(std::move(r));
  }
  return out;
}

float FreezeService::sleepProgress(doc::TrackId track) const {
  std::lock_guard lock(mutex_);
  const auto it = sleeps_.find(track.value);
  return it != sleeps_.end() && it->second.job ? it->second.job->progress.load(std::memory_order_relaxed) : 0.0f;
}

void FreezeService::holdSleepRenders(bool on) {
  if (holdSleep_.load(std::memory_order_acquire) == on) return;  // (asked for at every tick)
  std::lock_guard lock(mutex_);
  holdSleep_.store(on, std::memory_order_release);
  cv_.notify_all();
}

void FreezeService::setBehind(bool on) {
  std::lock_guard lock(mutex_);
  behind_ = on;
  cv_.notify_all();
}

bool FreezeService::pauseSleep(Job& job) {
  if (!holdSleep_.load(std::memory_order_relaxed)) return false;
  std::unique_lock lock(mutex_);
  const auto wanted = [&] {  // the thread, by a render that no hold is meant for
    return behind_ || std::any_of(jobs_.begin(), jobs_.end(), [](const std::shared_ptr<Job>& j) { return !j->sleep; });
  };
  cv_.wait(lock, [&] { return quit_ || job.cancel.load(std::memory_order_relaxed) || !holdSleep_.load(std::memory_order_relaxed) || wanted(); });
  job.gaveUp = !quit_ && !job.cancel.load(std::memory_order_relaxed) && holdSleep_.load(std::memory_order_relaxed);
  return job.gaveUp;
}

// ---- AF.3: the sleeping tracks' folder ---------------------------------------------------------------------------------

void FreezeService::setSleepLimit(uint64_t bytes) { sleepLimit_.store(bytes, std::memory_order_relaxed); }

void FreezeService::tidySleepRenders(const std::string& dir, bool clear) {
  std::lock_guard lock(mutex_);
  if (tidy_ && tidy_->clear && !clear) return;  // (it counts too)
  tidy_ = Tidy{pathFromUtf8(dir), clear, 0.0, clear ? 10 : 1};
  if (!worker_.joinable()) worker_ = std::thread([this] { workerMain(); });
  cv_.notify_all();
}

std::optional<uint64_t> FreezeService::sleepBytes() const {
  const uint64_t n = sleepBytes_.load(std::memory_order_acquire);
  return n != kNotCounted ? std::optional(n) : std::nullopt;
}

// Deletes the least recently used renders no track plays until the rest take `limit` at most (`clear`: all of them);
// returns what stays. `left`: files nobody plays that could not be deleted (still open).
uint64_t FreezeService::trimSleep(const fs::path& dir, uint64_t limit, bool clear, size_t* left) {
  struct File {
    fs::file_time_type used;
    uint64_t bytes = 0;
    fs::path wav, meta;
  };
  std::vector<File> files;
  uint64_t total = 0;
  std::error_code ec;
  for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
    if (it->path().extension() != ".wav") continue;
    std::error_code fec;
    File f;
    f.wav = it->path();
    f.meta = fs::path(f.wav).replace_extension(".json");
    f.bytes = fs::file_size(f.wav, fec);
    if (fec) continue;
    f.used = fs::last_write_time(f.meta, fec);
    if (fec) f.used = fs::last_write_time(f.wav, fec);
    total += f.bytes;
    files.push_back(std::move(f));
  }
  std::sort(files.begin(), files.end(), [](const File& a, const File& b) { return a.used < b.used; });
  for (const File& f : files) {
    if (!clear && total <= limit) break;
    std::lock_guard folder(opt_.sleepUsers->folder);
    if (usedByAny(utf8Of(f.wav))) continue;
    std::error_code rec;
    if (fs::remove(f.wav, rec) && !rec) {
      total -= f.bytes;
      removeQuietly(f.meta);
    } else if (left != nullptr) {
      ++*left;
    }
  }
  sleepBytes_.store(total, std::memory_order_release);
  return total;
}

// Before a sleeping track's render: whether it may be written, at the most it can take (stereo, the whole tail).
Status FreezeService::roomForSleep(const Job& job) {
  const auto rate = static_cast<double>(job.plan.key.rate);
  const TempoMap& tempo = job.plan.project->timeline->tempoMap;
  double frames = static_cast<double>(tempo.ticksToSamples(job.to, rate) - tempo.ticksToSamples(job.from, rate));
  if (!job.loop) frames += kFreezeTailSeconds * rate;
  const auto bytes = static_cast<uint64_t>(std::max(frames, 0.0) * 2.0 * sizeof(float));
  const uint64_t limit = sleepLimit_.load(std::memory_order_relaxed);
  if (bytes > limit || trimSleep(job.dir, limit - bytes) > limit - bytes) return freezeError("the recordings already use all of the disk space they may take (Preferences > Audio > Disk Space)");
  uint64_t free = 0;
  if (opt_.freeBytes) {
    free = opt_.freeBytes(job.dir);
  } else {
    std::error_code ec;
    const fs::space_info s = fs::space(job.dir, ec);
    free = ec ? 0 : s.available;
  }
  if (free < kSleepLeastFree + (job.loop ? 3 : 1) * bytes) return freezeError("the disk is nearly full");  // (a loop: two laps beside it)
  return Ok{};
}

void FreezeService::deliver(const std::shared_ptr<Job>& job) {  // mutex_ held
  (job->sleep ? sleepResults_ : results_).push_back(job);
}

void FreezeService::pluginsChanged(const std::vector<doc::DeviceId>& devices) {
  std::lock_guard lock(mutex_);
  for (auto& [id, e] : entries_) {
    if (!e.doc) continue;
    const std::vector<doc::DeviceId> own = pluginsOf(*e.doc);
    if (std::none_of(own.begin(), own.end(), [&](doc::DeviceId d) {
          return std::find(devices.begin(), devices.end(), d) != devices.end();
        }))
      continue;
    e.pluginsMoved = true;
    if (!e.job) queue(e, doc::TrackId{id}, e.projectDir, kFreezeDebounceSeconds);
    else if (e.job->captured) e.job->again = true;  // (a render is not cut short: a plugin that reports often would never get one)
  }
}

void FreezeService::setRate(double rate) {
  std::lock_guard lock(mutex_);
  opt_.rate = rate;  // the next sync sees every entry at another rate: stale, re-planned
  bump();
}

bool FreezeService::sleepRuns(doc::TrackId track) const {
  std::lock_guard lock(mutex_);
  const auto it = sleeps_.find(track.value);
  if (it == sleeps_.end() || !it->second.job) return false;
  const Job& job = *it->second.job;
  return job.done || (running_.get() == &job && job.planned && !holdSleep_.load(std::memory_order_relaxed));
}

uint64_t FreezeService::generation() const {
  const uint64_t g = gen_.load(std::memory_order_acquire) << 8;
  if (!freezing_.load(std::memory_order_acquire)) return g;
  std::lock_guard lock(mutex_);
  const float p = running_ && !running_->sleep ? running_->progress.load(std::memory_order_relaxed) : 0.0f;
  return g + 1 + static_cast<uint64_t>(100.0f * std::clamp(p, 0.0f, 1.0f));
}

bool FreezeService::empty() const {
  std::lock_guard lock(mutex_);
  return entries_.empty();
}

std::vector<FreezeService::Render> FreezeService::renders() const {
  std::lock_guard lock(mutex_);
  std::vector<Render> out;
  for (const auto& [id, e] : entries_)
    if (e.file) out.push_back(*e.file);
  return out;
}

FreezeStatus FreezeService::status(doc::TrackId track) const {
  std::lock_guard lock(mutex_);
  FreezeStatus s;
  const auto it = entries_.find(track.value);
  if (it == entries_.end()) return s;
  const Entry& e = it->second;
  if (e.file && e.file->current) {  // (a job meanwhile copies it into a new folder: it plays)
    s.state = FreezeState::Ready;
    s.progress = 1.0f;
  } else if (e.job) {
    s.state = FreezeState::Rendering;
    s.progress = e.job->progress.load(std::memory_order_relaxed);
    s.waiting = !e.job->done && (running_ != e.job || !e.job->planned);
  } else if (!e.error.empty()) {
    s.state = FreezeState::Failed;
    s.error = e.error;
  } else {
    s.state = FreezeState::Rendering;  // (synced, nothing queued: not reached)
    s.waiting = true;
  }
  return s;
}

std::vector<std::string> FreezeService::takeSuperseded() {
  std::lock_guard lock(mutex_);
  return std::exchange(superseded_, {});
}

bool FreezeService::waitIdle(double timeoutSeconds) {
  const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeoutSeconds);
  std::unique_lock lock(mutex_);
  auto idle = [&] { return jobs_.empty() && !running_ && !tidy_ && !tidying_ && !unused_; };
  if (opt_.pluginMainThread == nullptr || !opt_.pluginMainThread->onOwnerThread())
    return cv_.wait_until(lock, until, idle);
  // VP.5: on the main thread a render may wait for it (its plugin calls): drain while waiting.
  for (;;) {
    if (cv_.wait_for(lock, std::chrono::milliseconds(1), idle)) return true;
    if (std::chrono::steady_clock::now() >= until) return false;
    lock.unlock();
    (void)opt_.pluginMainThread->drain();
    lock.lock();
  }
}

FreezeService::Stats FreezeService::stats() const {
  std::lock_guard lock(mutex_);
  return stats_;
}

void FreezeService::finish(const std::shared_ptr<Job>& job) {  // mutex_ held
  job->done = true;
  const auto it = std::find(jobs_.begin(), jobs_.end(), job);
  if (it != jobs_.end()) jobs_.erase(it);
  deliver(job);
}

// The strays of a folder (pq/app/freeze_cache.h), once, before anything is rendered into it. `shared`: the sleeping tracks'.
// (What this service cancels or replaces goes where that happens: renderJob, takeResults.)
void FreezeService::sweep(const fs::path& dir, bool shared) {
  if (std::find(swept_.begin(), swept_.end(), dir) != swept_.end()) return;
  swept_.push_back(dir);
  const fs::path project = shared ? fs::path() : dir.parent_path().parent_path();
  if (!shared && anotherServiceIn(project)) return;
  std::vector<doc::Snapshot> docs;
  {
    std::lock_guard lock(mutex_);
    if (synced_) docs.push_back(synced_);
  }
  uint64_t n = 0;
  try {
    n = sweepStrayRenders(dir, project, docs, opt_.unused, [this](const fs::path& f) {
      std::lock_guard folder(opt_.sleepUsers->folder);
      std::error_code ec;
      return !usedByAny(utf8Of(f)) && fs::remove(f, ec) && !ec;
    });
  } catch (const std::exception&) {  // (as in trimUnusedNow)
  }
  std::lock_guard lock(mutex_);
  stats_.swept += n;
}

void FreezeService::planJob(const std::shared_ptr<Job>& job) {
  // AF.0: the plugins' states as they are now, named by content as a save names them (so a save and a reopening find the
  // same key): hashed here, rendered by renderJob.
  doc::Snapshot project = job->plan.project;
  if (opt_.pluginMainThread != nullptr && opt_.capturePlugins && project && hasPlugins(*project)) {
    {
      std::lock_guard lock(mutex_);
      job->captured = true;
    }
    PluginStates states;
    const std::vector<doc::DeviceId> ids = pluginsOf(*project);
    opt_.pluginMainThread->call([&] { states = opt_.capturePlugins(ids); });
    std::vector<std::pair<doc::DeviceId, std::string>> names;
    for (const auto& [id, blob] : states)
      if (!blob.empty()) names.emplace_back(id, stateKey(blob));
    project = std::make_shared<const doc::Project>(doc::withPluginStates(*project, names));
    job->states = std::make_shared<const PluginStates>(std::move(states));
  }
  Result<FreezePlan> planned = planDocument(std::move(project), static_cast<double>(job->rate), job->projectDir);
  if (planned && job->sleep) {  // AF.2: another file than a frozen track's of the same content, one per loop
    if (!job->loop) job->from = 0, job->to = planned->to;
    planned->key.content = fnv("sleep:" + std::to_string((job->loop ? 1 : 0) + (job->unheard ? 2 : 0)) + ":" + std::to_string(job->from) + ":" +
                               std::to_string(job->to) + ":" + hex64(planned->key.content));
  }
  sweep(job->dir, job->sleep);
  std::optional<Render> have;  // the track's file now, and the key it was made for
  FreezeKey haveKey;
  {
    std::lock_guard lock(mutex_);
    running_.reset();
    if (job->cancel.load(std::memory_order_relaxed)) {
      cv_.notify_all();
      return;
    }
    ++stats_.planned;
    if (!planned) {
      job->error = planned.error().message;
      ++stats_.failed;
      finish(job);
      cv_.notify_all();
      bump();
      if (opt_.notify) opt_.notify();
      return;
    }
    job->plan = std::move(*planned);
    const auto it = job->sleep ? entries_.end() : entries_.find(job->track.value);
    if (it != entries_.end() && it->second.job == job && it->second.file) {
      have = it->second.file;
      haveKey = it->second.fileKey;
    }
  }
  // What to reuse: the track's own file (the same key: another folder, M6, or the same file), else the folder's cache.
  std::optional<Render> found;
  std::string error;
  if (have && haveKey == job->plan.key) {
    const fs::path from = pathFromUtf8(have->path);
    if (from.parent_path() == job->dir) {
      found = have;
    } else {
      std::error_code ec;
      fs::create_directories(job->dir, ec);
      const fs::path to = job->dir / pathFromUtf8(freezeFileName(job->track, job->plan.key));
      fs::path part = to;
      part += ".part";
      fs::copy_file(from, part, fs::copy_options::overwrite_existing, ec);
      if (!ec) fs::rename(part, to, ec);
      if (!ec) {
        if (Status st = writeCacheMeta(job->dir, job->track, job->plan.key, to, have->frames, have->channels); st) {
          found = have;
          found->path = utf8Of(to);
        }
      } else {
        removeQuietly(part);  // (the copy failed: it renders instead)
      }
    }
  }
  std::unique_lock folder(opt_.sleepUsers->folder, std::defer_lock);
  if (job->sleep) folder.lock();  // TB.5: until finish() below
  if (!found) found = lookupCache(job->dir, job->track, job->plan.key, job->sleep);
  if (found) {  // AF.3, trimUnused: used now
    std::error_code ec;
    fs::last_write_time(metaPath(job->dir, job->track, job->plan.key, job->sleep), fs::file_time_type::clock::now(), ec);
  }
  bool stale = false;
  {
    std::lock_guard lock(mutex_);
    if (job->cancel.load(std::memory_order_relaxed)) {
      cv_.notify_all();
      return;
    }
    if (!found) {
      job->planned = true;  // renders next
      const auto it = entries_.find(job->track.value);
      stale = it != entries_.end() && it->second.job == job && it->second.file && it->second.file->current;
      if (stale) results_.push_back(job);  // (not done: takeResults stops the old render)
      cv_.notify_all();
    }
  }
  if (!found) {
    if (folder.owns_lock()) folder.unlock();
    if (stale && opt_.notify) opt_.notify();
    return;
  }
  {
    std::lock_guard lock(mutex_);
    if (job->cancel.load(std::memory_order_relaxed)) {
      cv_.notify_all();
      return;
    }
    job->ok = true;
    job->path = found->path;
    job->out.frames = found->frames;
    job->out.channels = found->channels;
    job->cached = true;
    ++stats_.cacheHits;
    finish(job);
  }
  if (folder.owns_lock()) folder.unlock();
  cv_.notify_all();
  bump();
  if (opt_.notify) opt_.notify();
}

void FreezeService::renderJob(const std::shared_ptr<Job>& job) {
  std::error_code ec;
  fs::create_directories(job->dir, ec);
  const fs::path wav = job->dir / pathFromUtf8(freezeFileName(job->track, job->plan.key));
  OwnRenderRequest rq;
  rq.project = job->plan.project;
  rq.track = job->track;
  rq.from = 0;
  rq.to = job->plan.to;
  rq.rate = static_cast<double>(job->plan.key.rate);
  rq.file = wav;
  rq.projectDir = job->projectDir;
  rq.chanceSeed = opt_.chanceSeed;
  rq.jit = opt_.jit;
  rq.cancel = &job->cancel;
  rq.progress = &job->progress;
  // VP.5 (Q332): the live plugin states planJob took and hashed; the render's instances live on the main thread too.
  if (job->states) {
    rq.pluginStates = job->states;
    rq.pluginMainThread = opt_.pluginMainThread;
  }
  const double begun = nowSeconds();
  if (job->sleep) {
    rq.from = job->from;
    rq.to = job->to;
  }
  Status room = !ec && job->sleep ? roomForSleep(*job) : Status(Ok{});  // AF.3
  struct Claim {  // TB.5: until the file counts as used (or is gone)
    SleepFolderUsers& users;
    std::string file;
    ~Claim() { release(); }
    void release() {
      if (file.empty()) return;
      std::lock_guard lock(users.folder);
      users.writing.erase(std::exchange(file, {}));
    }
  } claim{*opt_.sleepUsers, {}};
  if (!ec && room.ok() && job->sleep) {
    std::lock_guard folder(opt_.sleepUsers->folder);
    if (usedByAny(utf8Of(wav))) room = freezeError("another open project has the same render");  // (found when asked again)
    else opt_.sleepUsers->writing.insert(claim.file = utf8Of(wav));
  }
  Result<OwnRender> r = ec ? Result<OwnRender>(freezeError("cannot create " + utf8Of(job->dir) + ": " + ec.message()))
                        : !room.ok() ? Result<OwnRender>(room.error())
                        : job->sleep ? renderTrackAsHeard(rq, job->loop, job->unheard, &job->sleepStats, [&] { return pauseSleep(*job); })
                                     : renderTrackOwn(rq);
  job->renderSeconds = nowSeconds() - begun;
  bool ended = false;
  {
    std::lock_guard lock(mutex_);  // (the .json is written under it: a sync's cache lookup sees both files or neither)
    running_.reset();
    if (r && !r->cancelled && job->cancel.load(std::memory_order_relaxed)) {  // finished after its cancel: superseded
      if (!fileInUse(utf8Of(wav))) removeQuietly(wav);
      r->cancelled = true;
    }
    if (r && !r->cancelled)
      if (Status st = writeCacheMeta(job->dir, job->track, job->plan.key, wav, r->frames, r->channels, job->sleep); !st) {
        if (!fileInUse(utf8Of(wav))) removeQuietly(wav);
        r = st.error();
      }
    if (!r) {
      job->error = r.error().message;
      ++stats_.failed;
      ended = true;
    } else if (r->cancelled) {
      ++stats_.cancelled;
      if (std::exchange(job->gaveUp, false) && !quit_ && !job->cancel.load(std::memory_order_relaxed)) {  // later, from its beginning
        job->progress.store(0.0f, std::memory_order_relaxed);
        jobs_.push_front(job);
      }
    } else {
      job->ok = true;
      job->path = utf8Of(wav);
      job->out = *r;
      ++stats_.finished;
      ended = true;
    }
    if (ended) {
      job->done = true;
      deliver(job);
    }
  }
  claim.release();
  if (ended && job->ok && job->sleep) (void)trimSleep(job->dir, sleepLimit_.load(std::memory_order_relaxed));  // AF.3 (it counts)
  cv_.notify_all();
  bump();
  if (ended && opt_.notify) opt_.notify();
}

void FreezeService::workerMain() {
#ifdef _WIN32
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
  struct Done {  // VP.5: the destructor's drain ends here
    std::atomic<bool>& f;
    ~Done() { f.store(true, std::memory_order_release); }
  } done{workerDone_};
  for (;;) {
    std::shared_ptr<Job> job;
    bool render = false;
    {
      std::unique_lock lock(mutex_);
      cv_.wait(lock, [&] { return quit_ || !jobs_.empty() || tidy_ || unused_; });
      if (quit_) return;
      // A due job to plan first (planning is cheap and a load's cache hits must not wait behind a render), then a
      // planned one to render. The debounce: a newer edit cancels a job meanwhile.
      const double now = nowSeconds();
      double next = std::numeric_limits<double>::infinity();
      if (tidy_ && tidy_->due <= now) {  // AF.3
        Tidy t = *std::exchange(tidy_, std::nullopt);
        tidying_ = true;
        lock.unlock();
        sweep(t.dir, true);
        size_t left = 0;
        (void)trimSleep(t.dir, sleepLimit_.load(std::memory_order_relaxed), t.clear, &left);
        lock.lock();
        tidying_ = false;
        if (t.clear && left > 0 && --t.tries > 0 && !tidy_) {
          t.due = now + 0.5;
          tidy_ = std::move(t);
        }
        cv_.notify_all();
        continue;
      }
      if (tidy_) next = tidy_->due;
      for (const std::shared_ptr<Job>& j : jobs_) {
        if (j->planned) continue;
        if (j->due <= now) {
          job = j;
          break;
        }
        next = std::min(next, j->due);
      }
      bool held = false;
      for (const bool sleep : {false, true})  // (AF.2: what the user froze first)
        for (const std::shared_ptr<Job>& j : jobs_)
          if (!job && j->planned && j->sleep == sleep) {
            if (sleep && holdSleep_.load(std::memory_order_relaxed)) {
              held = true;
              continue;
            }
            job = j;
            render = true;
          }
      if (unused_ && (!job || render)) {  // (after the plans: what they find counts as used)
        const Unused u = *std::exchange(unused_, std::nullopt);
        tidying_ = true;
        lock.unlock();
        trimUnusedNow(u);
        lock.lock();
        tidying_ = false;
        cv_.notify_all();
        continue;
      }
      if (!job && held && next == std::numeric_limits<double>::infinity()) {
        cv_.wait(lock);
        continue;
      }
      if (!job) {
        cv_.wait_for(lock, std::chrono::duration<double>(next - now));
        continue;
      }
      if (render) {
        jobs_.erase(std::find(jobs_.begin(), jobs_.end(), job));
        ++stats_.started;
      }
      running_ = job;
    }
    if (render) {
      freezing_.store(!job->sleep, std::memory_order_release);
      renderJob(job);
      freezing_.store(false, std::memory_order_release);
    } else {
      planJob(job);
    }
  }
}

}  // namespace pq::app
