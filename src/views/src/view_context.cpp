#include "pq/core/file_io.h"
#include "pq/views/project_tabs.h"
#include "pq/views/view_context.h"

#include "pq/views/depth_arcs.h"

#include "pq/document/panel.h"
#include "pq/document/plugin_devices.h"
#include "pq/views/note_preview.h"

#include <algorithm>
#include <array>
#include <filesystem>
#include <atomic>
#include <cassert>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <ctime>
#include <cwctype>
#include <thread>
#include <unordered_map>
#include <unordered_set>

#include "pq/document/audio_in.h"
#include "pq/document/commands.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/lanes.h"
#include "pq/document/lower.h"
#include "pq/document/paint_eq.h"
#include "pq/document/pitch_resolve.h"
#include "pq/document/racks.h"
#include "pq/document/samples.h"
#include "pq/graph/types.h"
#include "pq/document/serialize.h"
#include "pq/views/prefs/audio_prefs.h"
#include "pq/views/als_import.h"
#include "pq/views/arrangement/automation.h"
#include "pq/views/browser/library.h"
#include "pq/views/devices/analysis.h"
#include "pq/views/file_probes.h"
#include "pq/views/macro/macro_mode.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/live_modulation.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/panel/group_responses.h"
#include "pq/views/render_edit_port.h"
#include "pq/views/sample_analysis.h"
#include "pq/views/sample_drop.h"
#include "pq/views/view_steps.h"
#include "pq/views/waveforms.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_tracks.h"
#include "pq/media/transients.h"
#include "common/covered_by.h"

namespace pq::views {

doc::DeviceLoc ViewContext::findDevice(doc::DeviceId id) const {
  const doc::Snapshot& s = doc();
  if (!s || !id.valid()) return {};
  if (deviceIndexOf_.lock() != s) {
    deviceIndexOf_ = s;
    deviceLookups_ = 0;
    deviceIndex_.clear();
  }
  // A few lookups walk (a knob step asks one or two: no index per document then); more build the index once.
  constexpr uint32_t kWalks = 8;
  if (deviceIndex_.empty()) {
    if (++deviceLookups_ <= kWalks) return doc::findDevice(*s, id);
    doc::forEachTrack(*s, [&](const doc::Track& t, const doc::Track*) {
      for (uint32_t i = 0; i < t.devices.size(); ++i) deviceIndex_.push_back({t.devices[i]->id.value, doc::DeviceLoc{&t, t.devices[i].get(), i}});
    });
    // findDevice answers the first in walk order: a stable sort keeps it first among equal ids.
    std::stable_sort(deviceIndex_.begin(), deviceIndex_.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
    if (deviceIndex_.empty()) return {};
  }
  const auto it = std::lower_bound(deviceIndex_.begin(), deviceIndex_.end(), id.value,
                                   [](const auto& e, uint32_t v) { return e.first < v; });
  return it != deviceIndex_.end() && it->first == id.value ? it->second : doc::DeviceLoc{};
}

std::shared_ptr<const ViewContext::TrackBlocks> ViewContext::trackBlocks(doc::DeviceId id) const {
  const doc::DeviceLoc l = findDevice(id);
  if (l.track == nullptr) return nullptr;
  std::weak_ptr<const TrackBlocks>& kept = trackBlocks_[l.track->id.value];
  if (std::shared_ptr<const TrackBlocks> t = kept.lock(); t != nullptr && t->track == l.track) return t;
  auto made = std::make_shared<TrackBlocks>();
  made->track = l.track;
  made->byId.reserve(l.track->devices.size());
  for (const doc::DevicePtr& d : l.track->devices) made->byId.emplace(d->id.value, &d);
  kept = made;
  return made;
}

uint64_t ViewContext::wireEnds() const {
  const doc::Snapshot& s = doc();
  if (wireEnds_ != 0 && s == wireEndsOf_) return wireEnds_;
  static const doc::WireList kNone;
  const doc::WireList& now = s ? doc::wiresOf(*s) : kNone;
  if (wireEnds_ == 0 || !doc::sameWireEnds(wireEndsOf_ ? doc::wiresOf(*wireEndsOf_) : kNone, now)) ++wireEnds_;
  wireEndsOf_ = s;
  return wireEnds_;
}

const doc::Wire* ViewContext::audioInWire(doc::TrackId track) const {
  const doc::Snapshot& s = doc();
  if (!s) return nullptr;
  if (const uint64_t ends = wireEnds(); ends != audioInsOf_) {
    audioInsOf_ = ends;
    audioIns_.clear();
    const doc::AudioInCables cables(*s);
    for (const auto& [t, w] : cables.all()) audioIns_.emplace_back(t, w->id);
  }
  const auto it = std::lower_bound(audioIns_.begin(), audioIns_.end(), track.value, [](const auto& e, uint32_t v) { return e.first < v; });
  return it != audioIns_.end() && it->first == track.value ? doc::findWire(*s, it->second) : nullptr;
}

struct ViewContext::Derived {
  doc::Snapshot of;  // (held: what is below points into it)
  std::optional<doc::VoiceContexts> contexts;
  std::unordered_map<uint32_t, std::vector<doc::RackInfo>> racks;  // by track
  // macroMapping: outlives the document (compared with the next one; ids only).
  struct Macros {
    doc::Snapshot of;  // the document compared last (held)
    uint64_t ends = 0, tables = 0;
    std::vector<MacroMapping> list;  // sorted by (device, param), then in cable order
  };
  Macros macros;
  std::shared_ptr<const doc::GroupMixIndex> mixes;
  std::shared_ptr<const doc::WiresByTrack> wires;
};

ViewContext::Derived& ViewContext::derived() const {
  if (!derived_) derived_ = std::make_unique<Derived>();
  if (derived_->of != doc()) *derived_ = Derived{doc(), {}, {}, std::move(derived_->macros)};
  return *derived_;
}

bool ViewContext::isInstrumentGroup(doc::DeviceId d) const {
  if (!doc()) return false;
  Derived& c = derived();
  if (!c.contexts)
    if (const doc::VoiceContexts* planned = plannedVoiceContexts(); planned != nullptr) c.contexts = *planned;
  if (!c.contexts) c.contexts = doc::voiceContexts(*c.of);
  return c.contexts->blockOf(d) != nullptr;
}

const std::vector<doc::RackInfo>& ViewContext::racks(doc::TrackId track) const {
  static const std::vector<doc::RackInfo> kNone;
  if (!doc()) return kNone;
  Derived& c = derived();
  const auto [it, made] = c.racks.try_emplace(track.value);
  if (made)
    if (const doc::Track* t = doc::findTrackPtr(*c.of, track)) {
      if (!c.contexts)
        if (const doc::VoiceContexts* planned = plannedVoiceContexts(); planned != nullptr) c.contexts = *planned;
      // SS.8b: a track or two asked about (a knob step) look through the song's cables themselves; for more, they are put by track once.
      constexpr size_t kWalks = 3;
      if (c.wires == nullptr && c.racks.size() <= kWalks) {
        it->second = doc::findRacks(*c.of, *t, c.contexts);
      } else {
        const std::shared_ptr<const doc::WiresByTrack> wires = trackWires();
        const auto own = wires->find(track.value);
        it->second = doc::findRacks(*c.of, *t, c.contexts, own != wires->end() ? std::span<const doc::Wire* const>(own->second) : std::span<const doc::Wire* const>());
      }
    }
  return it->second;
}

const doc::GroupMixIndex* ViewContext::groupMixes() const { return sharedGroupMixes().get(); }  // (derived() keeps it)

std::shared_ptr<const doc::GroupMixIndex> ViewContext::sharedGroupMixes() const {
  if (!doc()) return nullptr;
  Derived& c = derived();
  if (c.mixes == nullptr) c.mixes = std::make_shared<const doc::GroupMixIndex>(*c.of);
  return c.mixes;
}

std::shared_ptr<const doc::WiresByTrack> ViewContext::trackWires() const {
  if (!doc()) return nullptr;
  Derived& c = derived();
  if (c.wires == nullptr) c.wires = std::make_shared<const doc::WiresByTrack>(doc::wiresByTrack(*c.of, *sharedGroupMixes()));
  return c.wires;
}

const doc::RackInfo* ViewContext::rackOfChain(doc::DeviceId d) const {
  const doc::DeviceLoc l = findDevice(d);
  if (l.track == nullptr) return nullptr;
  for (const doc::RackInfo& r : racks(l.track->id))
    if (r.findChain(d) != nullptr) return &r;
  return nullptr;
}

const ViewContext::MacroMapping* ViewContext::macroMapping(doc::DeviceId device, std::string_view param) const {
  const doc::Snapshot& s = doc();
  if (!s) return nullptr;
  Derived::Macros& t = derived().macros;
  if (t.of != s) {
    const uint64_t ends = wireEnds();
    if (!t.of || t.ends != ends || !doc::sameRackBlocks(*t.of, *s)) {
      ++t.tables;
      t.list.clear();
      // Per track with a macro's cable: the rack each chain, macro and selector is of (the first that has it: doc::rackOf).
      std::unordered_map<uint32_t, std::unordered_map<uint32_t, const doc::RackInfo*>> rackOf;
      for (const doc::Wire& w : doc::wiresOf(*s)) {
        if (w.toMixer() || w.param.empty() || !w.depth() || w.fromNoteSource()) continue;
        const doc::DeviceLoc l = findDevice(w.from);
        if (l.device == nullptr || !doc::isValueDevice(*l.device) || l.device->setting(doc::kMacroSetting) == nullptr) continue;
        const auto [of, made] = rackOf.try_emplace(l.track->id.value);
        if (made)
          for (const doc::RackInfo& r : racks(l.track->id)) {
            for (const doc::RackChain& c : r.chains) of->second.emplace(c.id.value, &r);
            if (r.selector.valid()) of->second.emplace(r.selector.value, &r);
            for (const doc::RackMacro& m : r.macros)
              if (m.block.valid()) of->second.emplace(m.block.value, &r);
          }
        const auto r = of->second.find(w.from.value);
        if (r == of->second.end()) continue;
        for (const doc::RackMapping& x : r->second->mappings)
          if (x.wire == w.id) t.list.push_back({w.to, w.param, w.id, r->second->id, w.from, x.macro});
      }
      std::stable_sort(t.list.begin(), t.list.end(), [](const MacroMapping& a, const MacroMapping& b) {
        return a.device != b.device ? a.device < b.device : a.param < b.param;
      });
    }
    t.of = s;
    t.ends = ends;
  }
  const auto it = std::lower_bound(t.list.begin(), t.list.end(), device, [&](const MacroMapping& m, doc::DeviceId d) {
    return m.device != d ? m.device < d : std::string_view(m.param) < param;
  });
  return it != t.list.end() && it->device == device && it->param == param ? &*it : nullptr;
}

uint64_t ViewContext::macroTables() const noexcept { return derived_ ? derived_->macros.tables : 0; }

bool ViewContext::wireInto(doc::DeviceId device, std::string_view param) const {
  if (const uint64_t ends = wireEnds(); ends != wiresIntoOf_) {
    wiresIntoOf_ = ends;
    wiresInto_.clear();
    if (const doc::Snapshot& s = doc())
      for (const doc::Wire& w : doc::wiresOf(*s))
        if (!w.param.empty()) wiresInto_.emplace_back(w.to.value, w.param);
    std::sort(wiresInto_.begin(), wiresInto_.end());
    wiresInto_.erase(std::unique(wiresInto_.begin(), wiresInto_.end()), wiresInto_.end());
  }
  const auto it = std::lower_bound(wiresInto_.begin(), wiresInto_.end(), device.value,
                                   [&](const std::pair<uint32_t, std::string>& e, uint32_t d) {
                                     return e.first != d ? e.first < d : std::string_view(e.second) < param;
                                   });
  return it != wiresInto_.end() && it->first == device.value && it->second == param;
}

namespace {

bool isSep(char c) noexcept { return c == '/' || c == '\\'; }

bool iequalsSuffix(std::string_view s, std::string_view suffix) noexcept {
  if (s.size() < suffix.size()) return false;
  const std::string_view tail = s.substr(s.size() - suffix.size());
  for (size_t i = 0; i < suffix.size(); ++i)
    if (std::tolower(static_cast<unsigned char>(tail[i])) != std::tolower(static_cast<unsigned char>(suffix[i]))) return false;
  return true;
}

std::string_view trimSeparators(std::string_view p) noexcept {
  // Keep a lone root ("/", "C:\") intact.
  while (p.size() > 1 && isSep(p.back()) && !(p.size() == 3 && p[1] == ':')) p.remove_suffix(1);
  return p;
}

TransportLoop loopOf(const doc::Project& p) noexcept { return {p.loop.start, p.loop.end, p.loop.enabled}; }

}  // namespace

std::string projectDirFromPickedPath(std::string_view picked) {
  std::string_view p = trimSeparators(picked);
  if (p.empty()) return {};
  size_t slash = p.size();
  while (slash > 0 && !isSep(p[slash - 1])) --slash;
  const std::string_view leaf = p.substr(slash);
  if (iequalsSuffix(leaf, doc::kProjectFileName) && leaf.size() == doc::kProjectFileName.size())
    return std::string(trimSeparators(p.substr(0, slash)));  // ".../X/project.pqd" → ".../X"
  if (iequalsSuffix(leaf, ".pqd") && leaf.size() > 4) return std::string(p.substr(0, p.size() - 4));  // "Song.pqd" → "Song"
  return std::string(p);
}

std::string projectNameOf(std::string_view dir) {
  const std::string_view p = trimSeparators(dir);
  if (p.empty()) return "Untitled";
  size_t slash = p.size();
  while (slash > 0 && !isSep(p[slash - 1])) --slash;
  const std::string_view leaf = p.substr(slash);
  return leaf.empty() ? std::string(p) : std::string(leaf);
}

// --- construction ---------------------------------------------------------------------------------------

ViewContext::ViewContext(TransportPort& transport) : transport_(transport) {
  waveforms_ = std::make_unique<Waveforms>(*this);
  sampleAnalysis_ = std::make_unique<SampleAnalysis>(*this);  // T6.8
  probes_ = std::make_unique<FileProbes>(*this);
  notePreviews_ = std::make_unique<NotePreviews>(*this);  // AP.7
  saved_ = store_.current();
  storeListener_ = store_.subscribe([this](const doc::StoreEvent& e) { onStoreEvent(e); });
  // Scopes of the default keymap, interned now so views can set them before the keymap file is applied.
  for (std::string_view s : {"arrangement", "pianoroll"}) (void)scope(s);
  macro_ = std::make_unique<MacroMode>(*this);  // T8.1 (before the actions: macro.toggle)
  macro_->onChanged = [this] { notify(view_change::kMacro); };
  registerGlobalActions();
  declareViewActions(kPianoRollActions);
  declareViewActions(kMosWheelActions);
  declareViewActions(kMixerActions);
  declareViewActions(kPrefsActions);
  declareViewActions(kMenuBarActions);  // SW.U1
  declareViewActions(kHelpActions);  // HK.1
  declareViewActions(kWindowActions);  // FS.1
  declareViewActions(kVisualizerActions);  // VS.1
  declareViewActions(kExportActions);  // EX.2
  declareViewActions(kTuningsActions);
  declareViewActions(kCircuitActions);
  declareViewActions(kDeviceChainActions);
  declareViewActions(kWiringActions);
  declareViewActions(kPatchActions);
  declareViewActions(kBrowserActions);
  syncLoop();
  library_ = std::make_unique<Library>(*this);  // last: it observes the context
}

// T5.8: a Collect All and Save in progress (the copy on its worker thread).
struct ViewContext::CollectJob {
  doc::CollectPlan plan;
  std::string dir;
  uint64_t document = 0;  // DocumentStore::serial: the project it was begun for
  doc::CollectOptions options;
  Status result = Ok{};
  std::atomic<bool> cancel{false};
  std::thread thread;
  ~CollectJob() {
    cancel.store(true, std::memory_order_relaxed);  // (the project closes: the file being copied goes, the copies made stay)
    if (thread.joinable()) thread.join();
  }
};

struct ViewContext::SaveCheck {
  std::string text, project;  // what was written; its name for the status line
  Status readable = Ok{};
  std::thread thread;
  ~SaveCheck() {
    if (thread.joinable()) thread.join();  // (a closing tab waits for it: at most what loading the song takes)
  }
};

DepthWireIndex& ViewContext::depthWires() const {  // MD.4
  if (!depthWires_) depthWires_ = std::make_unique<DepthWireIndex>();
  return *depthWires_;
}

ViewContext::~ViewContext() {
  library_.reset();        // T5.10: unsubscribes from this context first
  collectWorker_.reset();  // cancels a running copy
  nextSaveCheck_.reset();
  saveCheck_.reset();      // OPT H4: joins it
  waveforms_.reset();      // joins its workers
  sampleAnalysis_.reset();  // T6.8: joins its worker
  probes_.reset();         // T5.7: joins the probe workers
  notePreviews_.reset();   // AP.7: joins the preview worker
  store_.unsubscribe(storeListener_);
}

ViewContext::Subscription ViewContext::subscribe(doc::Listener listener) {
  const doc::ListenerId id = store_.subscribe(std::move(listener));
  return Subscription([this, id] { store_.unsubscribe(id); });
}

bool ViewContext::applyFromBackground(std::function<void()> edit) {
  if (waitingEdits_.empty() && !store_.inGesture()) {
    edit();
    return true;
  }
  if (waitingEdits_.empty()) {
    const doc::ListenerId id = store_.subscribeToEnds([this](const doc::StoreEvent&) {
      if (store_.inGesture() || !post_) return;
      // Posted: not from inside whoever ended the gesture, nor among the store's other listeners.
      post_([this, life = std::weak_ptr<char>(life_)] {
        if (!life.expired()) applyWaitingEdits();
      });
    });
    waitingSub_ = Subscription([this, id] { store_.unsubscribe(id); });
  }
  waitingEdits_.push_back(std::move(edit));
  return false;
}

void ViewContext::applyWaitingEdits() {
  while (!waitingEdits_.empty() && !store_.inGesture()) {
    const std::function<void()> edit = std::move(waitingEdits_.front());
    waitingEdits_.pop_front();
    if (waitingEdits_.empty()) waitingSub_.reset();
    edit();
  }
}

ViewContext::Subscription ViewContext::observe(std::function<void(uint32_t)> fn) {
  const uint32_t id = nextObserver_++;
  observers_.emplace_back(id, std::move(fn));
  return Subscription([this, id] {
    for (auto& o : observers_)
      if (o.first == id) o.second = nullptr;  // compacted in notify(); safe to call from inside a callback
  });
}

ViewContext::Subscription ViewContext::addCircuitsShown(std::function<void(std::vector<doc::TrackId>&)> fn) {
  const uint32_t id = nextObserver_++;
  circuitsShown_.emplace_back(id, std::move(fn));
  return Subscription([this, id] { std::erase_if(circuitsShown_, [id](const auto& c) { return c.first == id; }); });
}

void ViewContext::circuitsShown(std::vector<doc::TrackId>& out) const {
  for (const auto& c : circuitsShown_) c.second(out);
}

void ViewContext::forgetGone(double now) {  // (a clock that went back: a test's)
  std::erase_if(liveShown_, [now](const LiveShown& s) { return now < s.last || now - s.last > kGoneSeconds; });
}

void ViewContext::liveShown(doc::DeviceId d) {
  const double now = MetaFace::clockNow();
  const auto at = std::find_if(liveShown_.begin(), liveShown_.end(), [d](const LiveShown& s) { return s.device == d; });
  if (at != liveShown_.end() && now >= at->last && now - at->last <= kGoneSeconds) {
    at->last = now;
    return;
  }
  forgetGone(now);
  liveShown_.push_back({d, now, now});
}

void ViewContext::liveTracksShown(std::vector<doc::TrackId>& out) {
  forgetGone(MetaFace::clockNow());
  for (const LiveShown& s : liveShown_)
    if (s.last - s.since >= kGlanceSeconds)
      if (const doc::Track* t = findDevice(s.device).track; t != nullptr) out.push_back(t->id);
}

void ViewContext::notify(uint32_t bits) {
  // Index loop: an observer may subscribe others (appended) or unsubscribe (nulled) while we iterate, or notify
  // again (nested); entries are only removed by the outermost call.
  ++notifyDepth_;
  for (size_t i = 0; i < observers_.size(); ++i)
    if (observers_[i].second) {
      auto fn = observers_[i].second;  // keep the callable alive if it unsubscribes itself
      fn(bits);
    }
  if (--notifyDepth_ == 0) std::erase_if(observers_, [](const auto& o) { return !o.second; });
}

namespace {

// The lane that automates `r`; null: none (a track parameter's lives on its own track).
const doc::AutomationLane* laneFor(const doc::Project& p, const doc::ParamRef& r) {
  if (!doc::isAutomatable(r)) return nullptr;
  const auto on = [&](const doc::Track& t) -> const doc::AutomationLane* {
    const auto l = std::find_if(t.lanes.begin(), t.lanes.end(), [&](const doc::LanePtr& x) { return x->param == r; });
    return l != t.lanes.end() ? l->get() : nullptr;
  };
  if (doc::isTrackParam(r.kind) || doc::isDeviceParamKind(r.kind)) {  // T4.18: a device's lane on its track
    const doc::Track* t = doc::isTrackParam(r.kind) ? doc::findTrackPtr(p, doc::TrackId{r.owner}) : doc::laneHome(p, r);
    return t != nullptr ? on(*t) : nullptr;
  }
  const doc::AutomationLane* found = nullptr;
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    if (found == nullptr) found = on(t);
  });
  return found;
}
bool automated(const doc::Project& p, const doc::ParamRef& r) { return laneFor(p, r) != nullptr; }

// VS.24: `r` was changed under its automation: the lane was there and the step left it as it is. A step that writes the lane too (the
// EQ brush: a new band's Q and its lane at once) is an edit of the automation, and that is what is to be heard.
bool underItsLane(const doc::StoreEvent& e, const doc::ParamRef& r) {
  const doc::AutomationLane* l = laneFor(*e.after, r);
  return l != nullptr && l == laneFor(*e.before, r);
}

}  // namespace

void ViewContext::setDeviceLibrary(const doc::DeviceLibrary* lib) {
  store_.setDeviceLibrary(lib);  // GU.1: edits in units resolve curves with it
  if (devices_ == lib) return;
  devices_ = lib;
  cablePlans_ = nullptr;  // VS.27: they point into the one before
  viewLowering_ = nullptr, viewLoweringOf_ = nullptr;
  ++structural_;  // EQ.4
  structuralSerial_ = docSerial_;  // EQ.4b: (the current document starts the new revision: a lowering of it with this library is current)
  notify(view_change::kDevices);
}

void ViewContext::setModulationSource(ModulationSource* source) {
  if (modulation_ == source) return;
  modulation_ = source;
  notify(view_change::kModulation);
}

void ViewContext::setAnalysisSource(std::function<std::shared_ptr<TapRing>(doc::DeviceId)> tapOf, double sampleRate) {
  // A new source (another rate): the hub keeps the feeds displays still hold until they let go (their targets ask for
  // the new ones at their next frame).
  if (sampleRate > 0.0) sampleRate_ = sampleRate;
  if (analysis_) analysis_->setSource(std::move(tapOf), sampleRate);
  else  // the poster is looked up when a wake is posted (the app may set it later)
    analysis_ = std::make_unique<devices::AnalysisHub>(std::move(tapOf), sampleRate, [this](std::function<void()> f) {
      if (post_) post_(std::move(f));
    });
  if (signalTapOf_) analysis_->setPathSource(signalTapOf_);  // GU.7
}

devices::SpectrumFeed* ViewContext::analysisFeed(doc::DeviceId device) {
  return analysis_ ? analysis_->feed(device) : nullptr;
}

void ViewContext::setSignalTapSource(std::function<std::shared_ptr<TapRing>(doc::DeviceId, std::string_view)> tapOf) {
  signalTapOf_ = std::move(tapOf);
  if (analysis_) analysis_->setPathSource(signalTapOf_);
}

devices::SpectrumFeed* ViewContext::analysisFeed(doc::DeviceId device, std::string_view path) {
  if (!analysis_) return nullptr;
  return analysis_->feed(device, path);
}

LiveModulation& ViewContext::liveModulation() {
  if (!liveModulation_) liveModulation_ = std::make_unique<LiveModulation>(*this);
  return *liveModulation_;
}

GroupResponses& ViewContext::groupResponses() {
  if (!responses_) responses_ = std::make_unique<GroupResponses>(*this);
  return *responses_;
}

void ViewContext::setLowering(uint64_t serial, doc::Snapshot from, std::shared_ptr<const doc::LoweredProject> lowered) {
  if (!lowered || serial < loweringSerial_) return;  // (an older compile's, arriving late)
  loweringSerial_ = serial;
  loweringFrom_ = std::move(from);
  lowering_ = std::move(lowered);
  if (serial >= structuralSerial_) notify(view_change::kResponses);
}

void ViewContext::setWireErrors(std::vector<std::pair<doc::WireId, std::string>> errors) {
  std::sort(errors.begin(), errors.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  if (errors == wireErrors_) return;
  wireErrors_ = std::move(errors);
  notify(view_change::kWireErrors);
}

const std::string* ViewContext::wireError(doc::WireId w) const noexcept {
  const auto it = std::lower_bound(wireErrors_.begin(), wireErrors_.end(), w, [](const auto& e, doc::WireId x) { return e.first < x; });
  return it != wireErrors_.end() && it->first == w ? &it->second : nullptr;
}

std::shared_ptr<const doc::LoweredProject> ViewContext::currentLowering(doc::Snapshot* from) const {
  if (!lowering_ || loweringSerial_ < structuralSerial_) return nullptr;
  if (from != nullptr) *from = loweringFrom_;
  return lowering_;
}

// VS.19: the project has soloed somebody, or nobody any more (a track that comes back soloed, too), or all who are listened to are gone.
static bool stopsListening(const doc::Project& was, const doc::Project& is, const std::vector<doc::TrackId>& to) {
  const auto in = [](const std::vector<doc::TrackId>& v, doc::TrackId t) { return std::find(v.begin(), v.end(), t) != v.end(); };
  std::vector<doc::TrackId> had;
  doc::forEachTrack(was, [&](const doc::Track& t, const doc::Track*) { if (t.mixer.solo) had.push_back(t.id); });
  bool moved = false, left = to.empty();
  doc::forEachTrack(is, [&](const doc::Track& t, const doc::Track*) {
    moved = moved || t.mixer.solo != in(had, t.id);
    left = left || in(to, t.id);
  });
  return moved || !left;
}

void ViewContext::listen(std::optional<std::vector<doc::TrackId>> tracks) {
  if (tracks == listening_) return;
  listening_ = std::move(tracks);
  notify(view_change::kKeyboard);
}

doc::ops::EditResult ViewContext::pressSolo(std::span<const doc::TrackId> tracks, bool additive) {
  const doc::Project& p = *doc();
  const auto own = [&](doc::TrackId x) { const doc::Track* t = doc::findTrackPtr(p, x); return t == nullptr || t->mixer.solo; };
  std::vector<doc::TrackId> rest = listening_.value_or(std::vector<doc::TrackId>{});
  if (!tracks.empty() && std::all_of(tracks.begin(), tracks.end(), [&](doc::TrackId t) { return !own(t) && std::erase(rest, t) != 0; })) {
    if (std::all_of(rest.begin(), rest.end(), own)) listen(std::nullopt);
    else listen(std::move(rest));
    doc::ops::Edit none;
    none.command = doc::Batch{};
    return none;
  }
  doc::ops::EditResult e = doc::ops::toggleTracksSolo(p, tracks, additive, listening());
  if (e && e->empty()) listen(std::nullopt);  // (as the project has it)
  return e;
}

// BR22.H: "Undo Insert MIDI Clip" names the last step taken back: gone as soon as something new is done.
void ViewContext::forgetUndoStatus() {
  if (undoStatus_.empty()) return;
  if (status_ == undoStatus_) setStatus(std::string());
  undoStatus_.clear();
}

void ViewContext::onStoreEvent(const doc::StoreEvent& e) {
  if (e.kind == doc::StoreEventKind::Dispatch || e.kind == doc::StoreEventKind::Reset) forgetUndoStatus();
  if (e.before != e.after || e.kind == doc::StoreEventKind::Reset) ++docSerial_;  // EQ.4b
  if (e.kind == doc::StoreEventKind::Reset) eqs_ = nullptr;  // VS.27: (they hold the other project)
  if (e.kind == doc::StoreEventKind::Reset) selectedTracks_.clear();  // VS.33: they are the other project's (whoever shows them reads them again now)
  if (e.kind == doc::StoreEventKind::Reset) configuring_.clear();  // BR.S (audit finding 17): device ids restart per project
  // (VS.53: a gesture's commit names what all of its steps changed, and changes nothing: the link compiles nothing for it, so a
  // revision that began there would wait for its lowering until the next structural edit, the response displays with "no curve".)
  if (e.kind == doc::StoreEventKind::Reset || (e.before != e.after && e.changes.structural())) {
    ++structural_;  // EQ.4
    structuralSerial_ = docSerial_;
    freezeDirty_ = true;  // FZ.3: the frozen tracks may have changed (SetTrackFrozen is structural)
  }
  // FD.10: the lane tab goes with its module (and with the project: ids restart). SW-A-05: and with its lane — the cable
  // narrowed below it (N set lower), or the module left its lane cable: the controls show All again (an edit would
  // otherwise go to a lane nothing plays).
  if ((laneTab_ || spreadTool_) && (e.kind == doc::StoreEventKind::Reset || e.after == nullptr || e.changes.structural())) {
    std::optional<doc::LaneWidths> widths;  // (one estimate, only when a structural change meets a tab or the tool)
    auto lanesOf = [&](doc::DeviceId module) -> uint32_t {
      if (e.kind == doc::StoreEventKind::Reset || e.after == nullptr) return 0;
      const doc::DeviceLoc l = doc::findDevice(*e.after, module);
      if (l.device == nullptr) return 0;
      if (!widths) widths.emplace(doc::laneWidths(*e.after));
      const doc::LaneTabsOwner o = doc::laneTabsOwner(*widths, l.list(), *l.device);
      return o.module == module ? o.lanes : 0u;
    };
    if (laneTab_ && laneTab_->lane >= lanesOf(laneTab_->module)) {
      laneTab_.reset();
      ++laneTabSerial_;
    }
    // FD.12: so does the spread tool (with the module's lanes).
    if (spreadTool_ && lanesOf(spreadTool_->module) == 0) {
      spreadTool_.reset();
      ++laneTabSerial_;
    }
  }
  if (e.kind == doc::StoreEventKind::Reset || !(e.before->loop == e.after->loop)) syncLoop();
  // T5.8: the sample table changed (a drop, undo / redo of one): resolve it again (cheap: a file check per entry).
  if (e.kind != doc::StoreEventKind::SamplesRelocated && e.kind != doc::StoreEventKind::Reset &&
      e.after->samples != resolvedFor_)
    refreshSamples(false);  // inside a notification: resolve only (a relocation would notify again)
  // T3.15: a hand-made change of an automated parameter overrides its automation (Live); undo / redo do not.
  bool overridesChanged = false;
  if (e.kind == doc::StoreEventKind::Reset) {
    overridesChanged = !overrides_.empty();
    overrides_.clear();
    autoTakes_.clear();  // AR.1
  } else {
    // AR.1: while recording with Automation Arm on, a Param change is a touch (recordTouch); a gesture's end releases.
    const bool paramChange = e.kind == doc::StoreEventKind::Dispatch && e.changes.has(doc::kChangeParam);
    const std::optional<Ticks> rec = paramChange && noTouch_ == 0 ? recordTick(*e.after) : std::nullopt;
    if (e.kind == doc::StoreEventKind::GestureCommit || e.kind == doc::StoreEventKind::GestureCancel)
      overridesChanged = releaseTouches(e.kind == doc::StoreEventKind::GestureCancel);
    if (paramChange)
      for (const doc::ParamRef& r : e.changes.params) {
        if (rec && recordTouch(e, r, *rec)) {
          overridesChanged = true;
          continue;
        }
        const auto it = std::lower_bound(overrides_.begin(), overrides_.end(), r);
        if ((it == overrides_.end() || !(*it == r)) && underItsLane(e, r)) {
          overrides_.insert(it, r);
          overridesChanged = true;
        }
      }
    if (!overrides_.empty() && e.changes.has(doc::kChangeStructural)) {
      const size_t n = overrides_.size();
      std::erase_if(overrides_, [&](const doc::ParamRef& r) { return !automated(*e.after, r); });
      overridesChanged = overridesChanged || overrides_.size() != n;
    }
  }
  if (overridesChanged) notify(view_change::kAutomation);
  if (listening_ && (e.kind == doc::StoreEventKind::Reset || stopsListening(*e.before, *e.after, *listening_))) listen(std::nullopt);
  syncAutoArm();  // KB.1: a track armed or disarmed by hand, the selected track deleted or another kind
  const bool d = dirty();
  if (d != lastDirty_) {
    lastDirty_ = d;
    notify(view_change::kProject);
  }
}

void ViewContext::syncLoop() {
  const TransportLoop l = loopOf(*store_.current());
  if (loopSentValid_ && l == loopSent_) return;
  loopSent_ = l;
  loopSentValid_ = true;
  transport_.setLoop(l);
}

// --- project I/O ----------------------------------------------------------------------------------------

void ViewContext::viewStateChanged() {
  viewStateDirty_ = true;
  if (!lastDirty_) {
    lastDirty_ = true;
    notify(view_change::kProject);
  }
}

void ViewContext::pluginStateChanged() {
  pluginStateDirty_ = true;
  ++pluginStateRev_;
  if (!lastDirty_) {
    lastDirty_ = true;
    notify(view_change::kProject);
  }
}

void ViewContext::setBlockClipboard(doc::DeviceSet blocks) {
  BlockClipboard c;
  c.set = std::move(blocks);
  c.document = store_.serial();
  std::vector<uint32_t> samples;
  const auto& nudges = store_.view().patchNudges;
  for (const doc::DevicePtr& d : c.set.blocks.devices) {
    if (d->plugin)
      if (std::vector<uint8_t> s = pluginStateOf(d->id); !s.empty()) c.plugins.emplace_back(d->id, std::move(s));
    doc::metaSamplesOf(*d, samples);
    if (const auto it = nudges.find(d->id.value); it != nudges.end() && it->second.scale != 1.0f)
      c.scales.emplace_back(d->id.value, it->second.scale);
  }
  c.samples = doc::carrySamples(*doc(), samples, sampleRes_, projectDir_);
  clipboards_->keepTakes(c.samples, unsaved_.root);
  clipboards_->blocks = std::move(c);
  clipboards_->sweep();
}

void ViewContext::setClipClipboard(ClipClipboard c) {
  c.document = store_.serial();
  const doc::Project& p = *doc();
  std::vector<uint32_t> samples;
  for (ClipClipboard::Entry& e : c.clips) {
    const doc::AudioClip* a = e.clip.audio.get();
    if (a != nullptr) samples.push_back(a->sample.value);
    const doc::TuningAssignment own = a != nullptr ? a->tuning : e.clip.clip->tuning;
    doc::TuningId in = own.main;
    if (own.mode != doc::TuningMode::Main) {
      in = {};
      const bool asks = a != nullptr ? a->transpose.unit == doc::TransposeUnit::Steps && a->transpose.steps != 0 : !e.clip.clip->notes.empty();
      if (const std::optional<doc::TrackPath> at = asks ? doc::findTrack(p, e.track) : std::nullopt) in = doc::effectiveTuningRef(p, *at).main;
    }
    e.tuning = nullptr;
    for (const doc::TuningSlotPtr& s : *p.tunings)
      if (in.valid() && s->id == in) e.tuning = s;
    e.tuningCurves = e.tuning ? doc::curvesOf(p, in) : std::vector<doc::LanePtr>{};
  }
  c.samples = doc::carrySamples(p, samples, sampleRes_, projectDir_);
  clipboards_->keepTakes(c.samples, unsaved_.root);
  clipboards_->clips = std::move(c);
  clipboards_->tracks = {};
  clipboards_->grooveRange = {};
  clipboards_->sweep();
}

void ViewContext::setTrackClipboard(doc::ops::TrackSet tracks) {
  TrackClipboard c;
  c.document = store_.serial();
  const auto walk = [&](const auto& self, const doc::Track& t) -> void {
    for (const doc::DevicePtr& d : t.devices)
      if (d->plugin)
        if (std::vector<uint8_t> s = pluginStateOf(d->id); !s.empty()) c.plugins.emplace_back(d->id, std::move(s));
    for (const doc::TrackPtr& m : t.children) self(self, *m);
  };
  for (const doc::TrackPtr& t : tracks.tracks) walk(walk, *t);
  c.set = std::move(tracks);
  clipboards_->tracks = std::move(c);
  clipboards_->clips = {};
  clipboards_->grooveRange = {};
  clipboards_->sweep();
}

const doc::GrooveSlot* ViewContext::grooveClipboard(bool* here) const noexcept {
  const GrooveClipboard& c = clipboards_->groove;
  const doc::GrooveSlot* own = c.groove && c.document == store_.serial() ? doc::findGroove(*doc(), c.groove->id) : nullptr;
  if (here != nullptr) *here = own != nullptr;
  return own != nullptr ? own : c.groove.get();
}

void ViewContext::setGrooveClipboard(doc::GrooveId g) {
  const doc::GrooveSlot* s = doc::findGroove(*doc(), g);
  clipboards_->groove = {s != nullptr ? std::make_shared<const doc::GrooveSlot>(*s) : nullptr, doc::curvesOf(*doc(), g), store_.serial()};
}

Result<std::string> ViewContext::placeTake(const std::string& path) const {
  const std::string dir = projectDir_.empty() ? unsavedRecordingDir_ : projectDir_ + "/samples/recorded";
  if (dir.empty()) return Error{ErrorCode::NotFound, "this project has no folder for the recording that was copied", {}};
  return linkOrCopy(path, dir);
}

Result<doc::AdoptedSamples> ViewContext::sampleEntries(std::span<const doc::CarriedSample> samples, uint64_t document,
                                                       std::vector<std::string>& placed) {
  const auto place = [&](const std::string& path) {
    Result<std::string> to = placeTake(path);
    if (to) placed.push_back(*to);
    return to;
  };
  if (document != store_.serial()) return doc::adoptSamples(*doc(), store_.ids(), samples, sampleRes_, projectDir_, place);
  doc::AdoptedSamples out;
  for (const doc::CarriedSample& s : samples) {
    if (doc::findSample(*doc(), s.ref.id) != nullptr) continue;
    doc::SampleRef r = s.ref;  // its entry went since the copy (what added it was undone): back, as it was
    if (s.take) {
      Result<std::string> to = place(r.path);
      if (!to) return std::move(to).error();
      r.path = std::move(*to);
    }
    r.path = doc::storedSamplePath(r.path, projectDir_);
    out.added.push_back(std::move(r));
  }
  return out;
}

void ViewContext::dropPlaced(const std::vector<std::string>& placed) {
  std::error_code ec;
  for (const std::string& path : placed) std::filesystem::remove(pathFromUtf8(path), ec);  // (links or copies made just now)
}

doc::ops::EditResult ViewContext::pasteBlockClipboard(const PasteBlocksFn& make, std::string* note) {
  const BlockClipboard& c = clipboards_->blocks;
  std::vector<std::string> placed;  // recordings put into this project for it
  const auto pasteOnto = [&](const std::vector<doc::SampleRef>& added, const doc::DeviceSet& set) -> doc::ops::EditResult {
    const Result<doc::Snapshot> with = doc::withSamples(doc(), added);
    if (!with) return with.error();
    doc::ops::EditResult made = make(**with, set);
    if (!made) return made;
    return doc::ops::withSamplesFirst(std::move(*made), added);
  };
  doc::ops::EditResult e = [&]() -> doc::ops::EditResult {
    const Result<doc::AdoptedSamples> samples = sampleEntries(c.samples, c.document, placed);
    if (!samples) return samples.error();
    if (blockClipboardHere()) return samples->added.empty() ? make(*doc(), c.set) : pasteOnto(samples->added, c.set);
    uint32_t unbound = 0;
    doc::DeviceSet set = c.set;
    set.blocks = doc::rehomeBlocks(c.set.blocks, samples->ids, &unbound);
    doc::ops::EditResult made = pasteOnto(samples->added, set);
    if (!made) return made;
    if (note != nullptr) {
      if (!samples->added.empty())
        *note = std::to_string(samples->added.size()) + (samples->added.size() == 1 ? " sample" : " samples") + " added to the project";
      if (unbound > 0)
        *note += (note->empty() ? "" : "; ") + std::string(unbound == 1 ? "a Send / Return block has" : "Send / Return blocks have") + " no return track yet";
    }
    return made;
  }();
  if (e) seedPastedPlugins(*e, c.plugins);
  else dropPlaced(placed);
  return e;
}

void ViewContext::seedPluginCopies(const doc::ops::Edit& e) const {
  for (const auto& [from, to] : e.copies)
    if (const doc::Device* d = doc::findDevice(*doc(), from).device; d != nullptr && d->plugin) seedPluginState(to, pluginStateOf(from));
}

void ViewContext::seedPastedPlugins(const doc::ops::Edit& e, const PluginStates& states) const {
  for (const auto& [id, state] : states)
    for (const auto& [from, to] : e.copies)
      if (from == id) seedPluginState(to, state);
}

void ViewContext::afterLoad() {
  saved_ = store_.current();
  viewStateDirty_ = false;
  pluginStateDirty_ = false;
  textDrafts_.clear();
  if (detailClip_.clip.valid() || detailClip_.track.valid()) {
    detailClip_ = {};
    notify(view_change::kDetailClip);
  }
  lastDirty_ = false;
  if (transport_.playhead().playing) transport_.stop();
  startMarker_ = 0;
  transport_.locate(0);
  syncLoop();
  waveforms_->clear();  // T5.5: another project (its own cache folder)
  sampleAnalysis_->clear();  // T6.8
  refreshSamples();
  notify(view_change::kProject | view_change::kTransport);
}

void ViewContext::newProject() {
  const bool wasUntitled = projectDir_.empty();
  const std::string oldUnsaved = unsavedRecordingDir_;
  pluginStateFallback_.clear();  // VP.4b
  store_.view() = {};  // AU.2: before the Reset (its listeners read the view state)
  store_.reset(doc::makeDefaultProject(store_.ids()));
  projectDir_.clear();
  afterLoad();
  setStatus("New project");
  if (wasUntitled) discardUnsaved(oldUnsaved, true);  // T6.7b: the untitled project's recordings go with it
  unsavedRecordingDir_ = unsaved_.fresh ? unsaved_.fresh() : std::string();  // C1: its own folder
  releaseRecovery(heldRecovery());  // H1: a recovered document replaced (the user chose not to keep it)
}

// SW.U4: what to do next after a failed open (the status line), by what failed. The open set is never touched.
std::string openFailureText(std::string_view dirUtf8, const Error& e) {
  std::string hint;
  if (e.message.find("newer pqdaw") != std::string::npos) hint = "Update pqdaw to open it";
  else if (e.message.find("too old") != std::string::npos) hint = "This build cannot read projects that old";
  else if (e.code == ErrorCode::NotFound) hint = "Pick the folder that holds its " + std::string(doc::kProjectFileName) + " (File > Open)";
  else if (e.code == ErrorCode::Io) hint = "Check that the folder can be read (permissions, a drive that is not connected)";
  else if (e.code == ErrorCode::Parse || e.code == ErrorCode::Type) hint = "Its project file is damaged or not a pqdaw project";
  else hint = "Try another project folder";
  return "Could not open " + std::string(dirUtf8) + ": " + e.message + ". " + hint + "; the open set is unchanged";
}

Status ViewContext::openProject(std::string_view dirUtf8) {
  std::vector<std::string> repairs;  // AQ.4: one bad item does not cost the project
  Result<doc::LoadedProject> loaded = doc::loadProject(dirUtf8, {.fileName = {}, .repairs = &repairs});
  if (!loaded) {
    setStatus(openFailureText(dirUtf8, loaded.error()));
    return std::move(loaded).error();
  }
  openProject(dirUtf8, std::move(*loaded), repairs);
  return Ok{};
}

void ViewContext::openProject(std::string_view dirUtf8, doc::LoadedProject&& loaded, const std::vector<std::string>& repairs) {
  const bool wasUntitled = projectDir_.empty();
  // VP.4: the new folder while the store's Reset is announced (the playback link loads plugin states from it).
  projectDir_ = std::string(dirUtf8);
  pluginStateFallback_.clear();  // VP.4b
  store_.view() = std::move(loaded.view);  // AU.2: before the Reset, so its listeners see the new project's view state
  store_.reset(std::move(loaded.project));
  Result<std::string> kept = repairs.empty() ? Result<std::string>(std::string()) : doc::keepUnrepaired(projectDir_);  // before anything saves over it
  afterLoad();
  if (wasUntitled) discardUnsaved(unsavedRecordingDir_, true);  // T6.7b
  releaseRecovery(heldRecovery());  // H1: a recovered document replaced (the user chose not to keep it)
  if (!repairs.empty())
    setStatus("Opened " + projectName() + " without " + doc::repairSummary(repairs) +
              (kept ? ". The file as it was is kept as " + *kept : ". Save As keeps the file as it was (" + kept.error().message + ")"));
  else if (missing_.empty()) setStatus("Opened " + projectName());  // else the status line says which samples are missing
}

Status ViewContext::saveProject() {
  if (projectDir_.empty())
    return Error{ErrorCode::InvalidArgument, "the project has no location yet (Save As)", {}};
  return saveProjectAs(std::string(projectDir_));
}

// ---- untitled projects' recordings (T6.7, T6.7b; M6 review C1 / H1) ----------------------------------------------

namespace {

// A comparable form of a path: absolute, normal, backslashes, lower case (Windows paths ignore case), no trailing slash.
std::wstring pathKey(std::string_view p) {
  std::error_code ec;
  std::wstring w = std::filesystem::absolute(pathFromUtf8(p), ec).lexically_normal().wstring();
  std::replace(w.begin(), w.end(), L'/', L'\\');
  for (wchar_t& c : w) c = static_cast<wchar_t>(std::towlower(c));
  while (w.size() > 3 && w.back() == L'\\') w.pop_back();
  return w;
}

// `p` lies inside `root` (lexically, ignoring case), or is `root` itself when `orEqual`.
bool pathInside(std::string_view p, std::string_view root, bool orEqual) {
  const std::wstring a = pathKey(p), r = pathKey(root);
  if (a == r) return orEqual;
  return a.size() > r.size() && a.compare(0, r.size(), r) == 0 && a[r.size()] == L'\\';
}

}  // namespace

bool sameFolder(std::string_view a, std::string_view b) {
  if (a.empty() || b.empty()) return false;
  if (pathKey(a) == pathKey(b)) return true;
  std::error_code ec;  // a mapped drive and its share, a junction, letters the C locale does not fold
  return std::filesystem::equivalent(pathFromUtf8(a), pathFromUtf8(b), ec) && !ec;
}

bool ViewContext::usesSession(std::string_view dirUtf8) const {
  return (held_ && pathKey(held_->dir) == pathKey(dirUtf8)) || unsavedFolderInUse(dirUtf8, true);
}

void ViewContext::setUnsavedRecordings(UnsavedRecordings u) {
  unsaved_ = std::move(u);
  unsavedRecordingDir_ = projectDir_.empty() ? unsaved_.current : std::string();
}

bool ViewContext::unsavedFolderInUse(std::string_view dirUtf8, bool includeStore) const {
  if (!projectDir_.empty() && pathInside(projectDir_, dirUtf8, true)) return true;  // H1
  for (const std::string& p : savedUnsavedRefs_)
    if (pathInside(p, dirUtf8, false)) return true;
  if (!includeStore) return false;
  const doc::SampleList* clean = nullptr;  // searched last, without a hit: most steps have the same list as the one before
  auto refs = [&](const doc::Snapshot& s) {
    if (!s || s->samples.get() == clean) return false;  // (null: no samples)
    for (const doc::SampleRef& r : doc::samplesOf(*s))
      if (doc::isAbsoluteSamplePath(r.path) && pathInside(r.path, dirUtf8, false)) return true;
    clean = s->samples.get();
    return false;
  };
  if (refs(store_.current()) || refs(saved_)) return true;
  for (const doc::History::Entry& e : store_.history().entries())
    if (refs(e.before) || refs(e.after)) return true;
  return false;
}

void ViewContext::discardUnsaved(const std::string& dir, bool includeStore) {
  if (dir.empty() || !unsaved_.discard) return;
  if (unsavedFolderInUse(dir, includeStore) || (usedElsewhere_ && usedElsewhere_(dir))) {  // the last line of defence: a reference survives, the folder stays
    setStatus("Kept the unsaved recordings folder " + dir + ": a project still uses a file in it");
    return;
  }
  unsaved_.discard(dir);
}

// ---- M6 review L13: recordings of earlier runs that ended without cleaning up ------------------------------------------

std::vector<ViewContext::StaleRecordings> ViewContext::staleRecordings() const {
  std::vector<StaleRecordings> v = unsaved_.findStale ? unsaved_.findStale() : std::vector<StaleRecordings>{};
  if (held_) std::erase_if(v, [&](const StaleRecordings& s) { return pathKey(s.dir) == pathKey(held_->dir); });  // H1
  if (usedElsewhere_) std::erase_if(v, [&](const StaleRecordings& s) { return usedElsewhere_(s.dir); });  // TB.7
  return v;
}

void ViewContext::releaseRecovery(uint64_t serial) {
  if (!held_ || serial != heldSerial_) return;
  const StaleRecordings s = std::move(*held_);
  held_.reset();
  dropStaleSession(s);
}

std::vector<std::pair<std::string, std::string>> ViewContext::moveStaleTakes(const std::vector<std::string>& files,
                                                                             std::string_view toDir) {
  namespace fs = std::filesystem;
  std::vector<std::pair<std::string, std::string>> moved;
  std::error_code ec;
  const fs::path to = pathFromUtf8(toDir);
  fs::create_directories(to, ec);
  if (ec) return moved;
  // Moved (a rename on the same volume), never copied and deleted: the files are the user's only copy.
  for (const std::string& f : files) {
    const fs::path from = pathFromUtf8(f);
    fs::path dest = to / from.filename();
    for (int k = 2; fs::exists(dest, ec) && k < 1000; ++k)
      dest = to / fs::path(from.stem().u8string() + u8" " + fs::path(std::to_string(k)).u8string() + from.extension().u8string());
    std::error_code mec;
    fs::rename(from, dest, mec);
    if (!mec) moved.emplace_back(f, genericUtf8Of(dest));
  }
  return moved;
}

size_t ViewContext::returnUnplacedTakes(const std::vector<std::pair<std::string, std::string>>& moved) {
  namespace fs = std::filesystem;
  size_t n = 0;
  for (const auto& [from, to] : moved) {
    const std::wstring key = pathKey(to);
    const doc::SampleList& refs = doc::samplesOf(*store_.current());
    if (std::any_of(refs.begin(), refs.end(), [&](const doc::SampleRef& r) { return doc::isAbsoluteSamplePath(r.path) && pathKey(r.path) == key; }))
      continue;
    std::error_code ec;
    fs::rename(pathFromUtf8(to), pathFromUtf8(from), ec);
    if (ec) {
      ec.clear();
      fs::copy_file(pathFromUtf8(to), pathFromUtf8(from), ec);  // (still open: it was being read)
    }
    if (!ec) ++n;
  }
  return n;
}

size_t ViewContext::placeRecoveredTakes(const std::vector<std::string>& files) {
  if (files.empty()) return 0;
  (void)probes_->request(files);
  (void)probes_->wait(files, std::chrono::milliseconds(5000));
  std::vector<ProbedFile> audio;
  for (ProbedFile& f : probes_->snapshot(files))
    if (f.state == ProbedFile::State::Ready) audio.push_back(std::move(f));
  if (audio.empty()) return 0;
  SampleDropTarget target;
  target.kind = SampleDropTarget::Kind::AtEnd;
  const SampleDropPlan plan = planSampleDrop(*doc(), target, audio, 0, true);
  auto e = sampleDropEdit(*doc(), store_.ids(), plan, audio, {}, projectDir_);
  if (!e.ok()) return 0;
  // One undo step: the drop, then the track named "Recovered".
  doc::Batch b{"Recover Recordings", {}};
  b.commands.push_back(e->command);
  doc::ChangeSet changes;
  if (!e->tracks.empty())
    if (Result<doc::Snapshot> after = doc::apply(doc(), e->command, changes); after.ok())
      if (auto r = doc::ops::renameTrack(**after, e->tracks.front(), "Recovered"); r.ok()) b.commands.push_back(r->command);
  return store_.dispatch(doc::Command{std::move(b)}).ok() ? audio.size() : 0;
}

void ViewContext::dropStaleSession(const StaleRecordings& s) {
  namespace fs = std::filesystem;
  if (!unsaved_.discardStale) return;
  // Anything of the user's left outside the autosave folder (a take that could not be moved) keeps the session; a
  // `cache` folder (frozen-track renders: deletable, M5) does not. L2: an error while looking fails toward keeping.
  const std::wstring autosaveKey = s.autosave ? pathKey(s.autosave->dir) : std::wstring();
  bool left = false;
  std::error_code ec;
  fs::recursive_directory_iterator it(pathFromUtf8(s.dir), ec);
  if (ec) left = true;
  const fs::recursive_directory_iterator end{};
  for (; !left && !ec && it != end; it.increment(ec)) {
    std::error_code fec;
    const bool dir = it->is_directory(fec);
    if (fec) {
      left = true;
      break;
    }
    if (dir && ((!autosaveKey.empty() && pathKey(genericUtf8Of(it->path())) == autosaveKey) || it->path().filename() == "cache")) {
      it.disable_recursion_pending();
      continue;
    }
    left = !dir;  // a file (or anything else that is not a folder) is the user's
  }
  if (ec) left = true;
  if (!left) (void)unsaved_.discardStale(s.dir);
  else if (s.autosave) (void)unsaved_.discardStale(s.autosave->dir);  // offered later for its takes only
}

bool ViewContext::recoverStaleRecordings(const StaleRecordings& s) {
  if (!projectDir_.empty() || unsavedRecordingDir_.empty()) {
    setStatus("Recover recordings: only into a new, untitled project");
    return false;
  }
  const std::vector<std::pair<std::string, std::string>> moved = moveStaleTakes(s.files, unsavedRecordingDir_);
  if (moved.empty()) {
    setStatus("Recover recordings: no take could be moved out of " + s.dir);
    return false;
  }
  std::vector<std::string> files;
  for (const auto& [from, to] : moved) files.push_back(to);
  const size_t n = placeRecoveredTakes(files);
  // Those that could not be read go back: this project's folder goes with it when it is closed without saving.
  const size_t back = returnUnplacedTakes(moved);
  // The folder without its takes: gone when nothing else is left in it (nothing of the user's is deleted).
  StaleRecordings takesOnly = s;
  takesOnly.autosave.reset();
  dropStaleSession(takesOnly);
  setStatus(n > 0 ? "Recovered " + std::to_string(n) + " recording(s) from an earlier session" +
                        (back > 0 ? "; " + std::to_string(back) + " could not be read and stay in " + s.dir : std::string())
                  : "Recover recordings: the takes could not be read; they stay in " + s.dir);
  return n > 0;
}

bool ViewContext::recoverAutosave(const StaleRecordings& s) {
  if (!s.autosave) return false;
  const StaleAutosave& a = *s.autosave;
  std::vector<std::string> repairs;  // AQ.4
  Result<doc::LoadedProject> loaded = doc::loadProject(a.dir, {.fileName = {}, .repairs = &repairs});
  if (!loaded) {
    setStatus("Recover: could not read the autosave of " + a.name + ": " + loaded.error().message);
    return false;
  }
  const bool wasUntitled = projectDir_.empty();
  const std::string oldUnsaved = unsavedRecordingDir_;
  // VP.4b: the folders the playback link reads plugin states from while the Reset is announced: the project's, then
  // the autosave's own (its plugins/ holds the states autosaved since the last save).
  projectDir_ = a.originDir;
  pluginStateFallback_ = a.dir;
  store_.view() = std::move(loaded->view);  // AU.2: before the Reset (its listeners read the view state)
  store_.reset(loaded->project);  // D6: the history is not kept
  if (wasUntitled) discardUnsaved(oldUnsaved, true);  // T6.7b: the document it replaces
  std::vector<std::string> unreferenced;
  std::vector<std::pair<std::string, std::string>> moved;
  if (projectDir_.empty()) {
    // Untitled: its recordings (absolute paths into the dead session) move into the new document's own folder.
    unsavedRecordingDir_ = unsaved_.fresh ? unsaved_.fresh() : std::string();
    if (!unsavedRecordingDir_.empty() && !s.files.empty()) {
      moved = moveStaleTakes(s.files, unsavedRecordingDir_);
      const doc::SampleList& refs = doc::samplesOf(*store_.current());  // alive until the relocation below
      std::vector<doc::SampleRef> updated;
      for (const auto& [from, to] : moved) {
        const std::wstring key = pathKey(from);
        bool referenced = false;
        for (const doc::SampleRef& r : refs)
          if (doc::isAbsoluteSamplePath(r.path) && pathKey(r.path) == key) {
            doc::SampleRef n = r;
            n.path = doc::storedSamplePath(to, {});
            updated.push_back(std::move(n));
            referenced = true;
          }
        if (!referenced) unreferenced.push_back(to);
      }
      if (!updated.empty()) store_.relocateSamples(updated);  // not an undo step
    }
  }
  afterLoad();
  fitTimeWindow();
  saved_ = nullptr;  // D6: a recovered document is dirty (nothing on disk holds it)
  lastDirty_ = true;
  notify(view_change::kProject);
  const size_t placed = placeRecoveredTakes(unreferenced);  // takes recorded after the last autosave
  const size_t back = returnUnplacedTakes(moved);           // those that could not be read stay with the session
  // H1: the session's autosave is the only copy on disk of what was recovered until this session writes its own
  // autosave or saves: it stays (offered again after another crash), and goes with the session's leftovers then.
  releaseRecovery(heldRecovery());  // (an earlier recovery's: replaced through guardUnsaved)
  if (repairs.empty()) {  // app-9: with items left out it stays the only whole copy: not dropped, offered until the user discards it
    held_ = s;
    ++heldSerial_;
  }
  char when[16] = "?";
  const std::time_t t = static_cast<std::time_t>(a.savedAt);
  if (std::tm tm{}; localtime_s(&tm, &t) == 0) std::strftime(when, sizeof when, "%H:%M", &tm);
  setStatus("Recovered " + a.name + " (autosaved " + when + ")" +
            (placed > 0 ? ", " + std::to_string(placed) + " more recording(s) on the track Recovered" : std::string()) +
            (back > 0 ? ", " + std::to_string(back) + " could not be read and stay in " + s.dir : std::string()) +
            (repairs.empty() ? std::string() : " without " + doc::repairSummary(repairs) + ". The autosave as it was is kept"));  // AQ.4
  return true;
}

bool ViewContext::discardStaleRecordings(const StaleRecordings& s) {
  if (!unsaved_.recycleStale) return false;
  if (unsavedFolderInUse(s.dir, true) || (usedElsewhere_ && usedElsewhere_(s.dir))) {  // C1's last line of defence: a project of this run uses a file in it
    setStatus("Kept " + s.dir + ": a project uses a file in it");
    return false;
  }
  const Status done = unsaved_.recycleStale(s.dir);
  setStatus(done ? "The recordings of an earlier session are in the Recycle Bin"
                 : "Kept " + s.dir + ": it could not go to the Recycle Bin (" + done.error().message + ")");
  return done.ok();
}

namespace {

// Every sample of any snapshot (current, undo, redo), one entry per id, the current document's first.
std::vector<doc::SampleRef> samplesOfHistory(const doc::DocumentStore& store) {
  std::vector<doc::SampleRef> refs;
  std::unordered_set<uint32_t> seen;
  const void* last = nullptr;  // (neighbours share their table)
  auto collect = [&](const doc::Snapshot& s) {
    if (!s || !s->samples || s->samples.get() == last) return;
    last = s->samples.get();
    for (const doc::SampleRef& r : *s->samples)
      if (seen.insert(r.id.value).second) refs.push_back(r);
  };
  collect(store.current());
  for (const doc::History::Entry& e : store.history().entries()) {
    collect(e.before);
    collect(e.after);
  }
  return refs;
}

}  // namespace

// T6.7 / C1: every file of the untitled document's folder, referenced or not.
std::vector<ViewContext::TakeMove> ViewContext::moveUnsavedRecordings(std::string_view dirUtf8) const {
  namespace fs = std::filesystem;
  std::vector<TakeMove> moved;
  std::error_code ec;
  const fs::path from = pathFromUtf8(unsavedRecordingDir_);
  if (!fs::is_directory(from, ec)) return moved;
  const std::vector<doc::SampleRef> refs = samplesOfHistory(store_);
  const fs::path toDir = pathFromUtf8(dirUtf8) / "samples" / "recorded";
  fs::create_directories(toDir, ec);
  std::vector<fs::path> files;
  for (const fs::directory_entry& e : fs::directory_iterator(from, ec))
    if (e.is_regular_file(ec)) files.push_back(e.path());
  for (const fs::path& src : files) {
    if (unsaved_.takeWaits && unsaved_.takeWaits(genericUtf8Of(src))) continue;
    fs::path to = toDir / src.filename();
    for (int n = 2; fs::exists(to, ec); ++n)
      to = toDir / pathFromUtf8(genericUtf8Of(src.stem()) + " (" + std::to_string(n) + ")" + genericUtf8Of(src.extension()));
    const bool copied = !renameTake(genericUtf8Of(src), genericUtf8Of(to)).ok();
    if (copied) {
      // In use or another volume. A file still being recorded is open (the move is refused) and nothing references it
      // yet: it stays, and its take is moved when it is committed (ProjectLink::finishRecording). A referenced one is
      // copied; when even that fails the project keeps pointing into the folder, which a save then pins.
      const std::wstring key = pathKey(genericUtf8Of(src));
      if (std::none_of(refs.begin(), refs.end(), [&](const doc::SampleRef& r) { return doc::isAbsoluteSamplePath(r.path) && pathKey(r.path) == key; }))
        continue;
      if (!copyToNewFile(src, to)) continue;
    }
    moved.push_back({genericUtf8Of(src), genericUtf8Of(to), copied});
  }
  return moved;
}

std::vector<ViewContext::TakeMove> ViewContext::returnUnsavedRecordings(const std::vector<TakeMove>& moved) {
  namespace fs = std::filesystem;
  std::vector<TakeMove> stay;
  for (const TakeMove& m : moved) {
    if (m.copied) continue;  // (the document's own never left)
    const fs::path from = pathFromUtf8(m.from);
    if (!renameFile(pathFromUtf8(m.to), from)) stay.push_back(m);  // (never over another file)
  }
  return stay;
}

Status ViewContext::renameTake(const std::string& from, const std::string& to) const {
  return takeRename_ ? takeRename_(from, to) : renameFile(pathFromUtf8(from), pathFromUtf8(to));
}

// A copy that is not there any more (a drive that dropped out) or an original that cannot go: it stays, and is harmless.
void ViewContext::dropCopiedRecordings(const std::vector<TakeMove>& moved) const {
  namespace fs = std::filesystem;
  if (usedElsewhere_ && usedElsewhere_(unsavedRecordingDir_)) return;  // TB.7: a clip pasted into another tab
  for (const TakeMove& m : moved) {
    if (!m.copied) continue;
    std::error_code a, b, ec;
    const auto original = fs::file_size(pathFromUtf8(m.from), a), copy = fs::file_size(pathFromUtf8(m.to), b);
    if (!a && !b && original == copy) fs::remove(pathFromUtf8(m.from), ec);
  }
}

// The recordings go back to the untitled document's folder, so it is as before the save. One that cannot is played from
// where it is, by its absolute path: a relative one means nothing in a project without a folder.
Status ViewContext::saveFailed(std::string_view dirUtf8, Error e, const std::vector<TakeMove>& moved) {
  const std::vector<TakeMove> stay = returnUnsavedRecordings(moved);
  std::vector<doc::SampleRef> refs;
  if (!stay.empty())
    for (doc::SampleRef& r : samplesOfHistory(store_)) {
      if (!doc::isAbsoluteSamplePath(r.path)) continue;
      const std::wstring key = pathKey(r.path);
      const auto at = std::find_if(stay.begin(), stay.end(), [&](const TakeMove& m) { return pathKey(m.from) == key; });
      if (at == stay.end()) continue;
      r.path = doc::storedSamplePath(at->to, {});
      refs.push_back(std::move(r));
    }
  if (!refs.empty()) {
    store_.relocateSamples(refs);
    refreshSamples();
  }
  setStatus("Could not save " + std::string(dirUtf8) + ": " + e.message +
            (stay.empty() ? std::string() : ". " + std::to_string(stay.size()) + (stay.size() == 1 ? " recording is" : " recordings are") + " in its samples/recorded folder now"));
  return e;
}

Status ViewContext::saveProjectAs(std::string_view dirUtf8) {
  if (dirUtf8.empty()) return Error{ErrorCode::InvalidArgument, "save: empty project directory", {}};
  // VS.5: with what is still being worked out. That waits for the end of a gesture; one that is open now ends here, or a quit
  // after this save would lose it.
  (void)settledDoc();
  if (store_.waiting()) {
    (void)store_.commitGesture();
    (void)settledDoc();
  }
  if (!unsaved_.root.empty() && pathInside(dirUtf8, unsaved_.root, true)) {  // M6 review H1
    setStatus("Could not save " + std::string(dirUtf8) + ": that folder holds unsaved recordings and may be deleted");
    return Error{ErrorCode::InvalidArgument, "save: a project cannot be saved inside the unsaved recordings folder", {}};
  }
  if (tabs_ != nullptr && projectDir_ != dirUtf8)  // TB.5: they would overwrite each other's file and plugin states
    if (const std::string other = tabs_->projectOpenIn(dirUtf8, *this); !other.empty()) {
      setStatus("Could not save " + std::string(dirUtf8) + ": " + other + " is open from that folder in another tab");
      return Error{ErrorCode::InvalidArgument, "save: the folder's project is open in another tab", {}};
    }
  std::vector<std::pair<doc::DeviceId, std::string>> pluginStates;  // VP.4: the plugins' states first
  if (pluginStateSaver_) {
    auto st = pluginStateSaver_(std::string(dirUtf8));
    if (!st) return saveFailed(dirUtf8, st.error(), {});
    pluginStates = std::move(*st);
  }
  // What the samples are called from the new folder: in the saved file at once, in the document once that is written (a save
  // that fails leaves the document as it was).
  const bool renamed = projectDir_ != dirUtf8;
  const bool first = projectDir_.empty() && !unsavedRecordingDir_.empty();
  std::vector<TakeMove> moved;
  if (first) moved = moveUnsavedRecordings(dirUtf8);  // T6.7
  std::vector<doc::SampleRef> refs;
  if (renamed)
    for (doc::SampleRef& r : samplesOfHistory(store_)) {
      // T5.8: a project-relative sample stays where it is: saved elsewhere, the project references it by its absolute path
      // (Collect All and Save copies it into the new project).
      std::string at = doc::absoluteSamplePath(r.path, projectDir_);
      if (!doc::isAbsoluteSamplePath(at)) continue;
      if (!moved.empty()) {
        const std::wstring key = pathKey(at);
        const auto m = std::find_if(moved.begin(), moved.end(), [&](const TakeMove& x) { return pathKey(x.from) == key; });
        if (m != moved.end()) at = m->to;
      }
      at = doc::storedSamplePath(at, dirUtf8);
      if (at == r.path) continue;
      r.path = std::move(at);
      refs.push_back(std::move(r));
    }
  doc::Project savedDoc =
      pluginStates.empty() ? *store_.current() : doc::withPluginStates(*store_.current(), pluginStates);
  if (!refs.empty() && savedDoc.samples) {
    doc::SampleList list = *savedDoc.samples;
    for (doc::SampleRef& r : list)
      if (const auto n = std::find_if(refs.begin(), refs.end(), [&](const doc::SampleRef& x) { return x.id == r.id; }); n != refs.end()) r.path = n->path;
    savedDoc.samples = std::make_shared<const doc::SampleList>(std::move(list));
  }
  std::string written;
  if (Status s = doc::saveProject(dirUtf8, savedDoc, store_.view(), {.written = &written}); !s) return saveFailed(dirUtf8, s.error(), moved);
  if (renamed) projectDir_ = std::string(dirUtf8);  // (before the relocation is announced: its paths are this folder's)
  store_.relocateSamples(refs);
  if (first) {
    dropCopiedRecordings(moved);  // (only now: until project.pqd was written the originals were the only sure copy)
    std::error_code ec;
    std::filesystem::remove(pathFromUtf8(unsavedRecordingDir_), ec);  // gone when empty (a file left in it keeps it)
  }
  // AU.2: the states the saved file no longer names go, only now that it is written.
  if (pluginStatePruner_) pluginStatePruner_(std::string(dirUtf8), savedDoc);
  if (!unsaved_.root.empty())  // C1: a saved project still pointing into an unsaved folder pins it
    for (const doc::SampleRef& r : doc::samplesOf(*store_.current()))
      if (doc::isAbsoluteSamplePath(r.path) && pathInside(r.path, unsaved_.root, false)) savedUnsavedRefs_.push_back(r.path);
  // (FZ.2, AU.app M6: the frozen tracks' renders follow on the freeze service's thread: the link's next sync sees the
  // new folder and copies each playing render into its cache/freeze. Nothing is copied here.)
  saved_ = store_.current();
  viewStateDirty_ = false;
  pluginStateDirty_ = false;
  const bool wasDirty = lastDirty_;
  lastDirty_ = false;
  if (renamed || wasDirty) notify(view_change::kProject);
  if (renamed) refreshSamples();
  releaseRecovery(heldRecovery());  // H1: the saved file holds the recovered document now
  setStatus("Saved " + projectName());
  checkSaved(std::move(written));
  return Ok{};
}

void ViewContext::setUiPoster(UiPoster post) {
  post_ = std::move(post);
  finishSaveCheck();  // (it would post to the old one)
}

// AQ.4: a few ms per MB; a fault shows now, not at the next open.
void ViewContext::checkSaved(std::string text) {
  nextSaveCheck_ = std::make_unique<SaveCheck>();
  nextSaveCheck_->text = std::move(text);
  nextSaveCheck_->project = projectName();
  if (!saveCheck_) startSaveCheck();
}

void ViewContext::startSaveCheck() {
  saveCheck_ = std::move(nextSaveCheck_);
  SaveCheck* raw = saveCheck_.get();
  const auto read = [raw] {
    raw->readable = doc::checkProjectText(raw->text);
    std::string().swap(raw->text);
  };
  if (!post_) {
    read();
    finishSaveCheck();
    return;
  }
  raw->thread = std::thread([read, life = std::weak_ptr<char>(life_), post = post_, this] {
    read();
    post([life, this] {
      if (!life.expired()) finishSaveCheck();
    });
  });
}

void ViewContext::finishSaveCheck() {
  if (!saveCheck_) return;
  const std::unique_ptr<SaveCheck> done = std::move(saveCheck_);
  if (done->thread.joinable()) done->thread.join();
  if (nextSaveCheck_) startSaveCheck();  // that file is gone: what was saved since is what counts
  else if (!done->readable)
    setStatus("Saved " + done->project + ". One item will be left out when it is opened again (" + done->readable.error().message +
              "): please report it (F12)");
}

// --- project samples (T5.8) -------------------------------------------------------------------------------

void ViewContext::setSampleSearchFolders(std::vector<std::string> folders) {
  sampleFolders_ = std::move(folders);
  refreshSamples();
}

void ViewContext::refreshSamples(bool relocate) {
  const doc::Project& p = *store_.current();
  sampleRes_ = doc::resolveSamples(p, doc::SampleSearch{projectDir_, sampleFolders_});
  if (std::exchange(sampleTimesOf_, store_.serial()) != store_.serial()) sampleTimes_.clear();
  for (doc::SampleResolution& r : sampleRes_)
    if (!r.path.empty()) r.mtime = sampleTimes_.try_emplace(r.path, r.mtime).first->second;
  std::vector<doc::SampleRef> moved;
  for (const doc::SampleResolution& r : sampleRes_)
    if (r.relocated)
      if (const doc::SampleRef* old = doc::findSample(p, r.id)) {
        doc::SampleRef n = *old;
        n.path = *r.relocated;
        moved.push_back(std::move(n));
      }
  if (relocate && !moved.empty()) store_.relocateSamples(moved, &saved_);  // not an undo step; a project that was clean stays clean
  resolvedFor_ = store_.current()->samples;
  resolvedDir_ = projectDir_;
  const size_t before = missing_.size();
  missing_ = doc::missingSamples(*store_.current(), sampleRes_);
  if (!missing_.empty())  // SW.U4: the next step as the status line's button (File > Relink Missing Samples)
    setStatus(std::to_string(missing_.size()) + (missing_.size() == 1 ? " sample missing" : " samples missing") +
                  ": their clips play silence. Relink finds them in a folder",
              StatusAction{"Relink\xE2\x80\xA6", [this] {
                             if (dialogs_) dialogs_->chooseFolder([this](std::string folder) { (void)relinkMissingSamples(folder); });
                           }});
  else if (before != 0)
    setStatus("All samples found");
  samplesResolved();
}

void ViewContext::samplesResolved() {
  waveforms_->samplesResolved();  // T5.5: overviews of files that changed are dropped
  sampleAnalysis_->samplesResolved();  // T6.8
  notify(view_change::kSamples);  // T5.4: the playback link follows which samples can play
}

void ViewContext::sampleFilesRead(std::span<const ProbedFile> files) {
  std::unordered_map<std::string_view, const ProbedFile*> read;
  for (const ProbedFile& f : files)
    if (f.kind == ProbedFile::Kind::Audio && f.state == ProbedFile::State::Ready && f.contentHash != 0) read[f.absPath] = &f;
  if (read.empty()) return;
  // (Also of a file whose entry an undo took away: loaded again, it comes back as what it is now.)
  for (const auto& [path, f] : read)
    if (const auto known = sampleTimes_.find(f->absPath); known != sampleTimes_.end() && f->mtime != 0) known->second = f->mtime;
  std::vector<doc::SampleRef> now;
  std::string name;
  size_t changed = 0;
  bool rewritten = false;  // with the same hash
  for (doc::SampleResolution& r : sampleRes_) {
    const auto it = read.find(r.path);
    const doc::SampleRef* old = it != read.end() ? doc::findSample(*store_.current(), r.id) : nullptr;
    if (old == nullptr) continue;
    const ProbedFile& f = *it->second;
    const bool written = f.mtime != 0 && f.mtime != r.mtime;
    if (written) r.mtime = f.mtime;
    // The same content: nothing for the entry (what is made of it may differ: a recording's entry has at most two channels).
    const bool shape = f.frames == old->frames && f.rate == old->rate && f.channels == old->channels;
    const bool same = f.size == old->size && (f.contentHash == old->contentHash || (old->contentHash == 0 && shape));
    if (same && !written) continue;
    if (changed++ == 0) name = old->displayName;
    rewritten = rewritten || same;
    if (same) continue;
    doc::SampleRef n = *old;
    n.frames = f.frames;
    n.rate = f.rate;
    n.channels = f.channels;
    n.size = f.size;
    n.contentHash = f.contentHash;
    now.push_back(std::move(n));
  }
  if (changed == 0) return;
  if (rewritten) ++samplesRewritten_;
  store_.relocateSamples(now, &saved_);
  resolvedFor_ = store_.current()->samples;  // the same files at the same paths: nothing to look for
  // (The same hash: written again; whether it is another content nobody knows without reading the whole file.)
  setStatus((changed == 1 ? name : std::to_string(changed) + " samples") +
            (now.empty() ? (changed == 1 ? " was written again" : " were written again") : (changed == 1 ? " has changed" : " have changed")) +
            " on disk: the song plays " + (changed == 1 ? "it as it is now" : "them as they are now"));
  samplesResolved();
}

bool ViewContext::sampleAvailable(doc::SampleId id) const noexcept {
  for (const doc::SampleResolution& r : sampleRes_)
    if (r.id == id) return !r.path.empty();
  return false;
}

int64_t ViewContext::sampleTime(doc::SampleId id) const noexcept {
  for (const doc::SampleResolution& r : sampleRes_)
    if (r.id == id) return r.mtime;
  return 0;
}

uint64_t ViewContext::sampleVersion(doc::SampleId id) const noexcept {
  const doc::SampleRef* s = doc::findSample(*store_.current(), id);
  return s != nullptr ? media::analysisKey(s->contentHash, s->frames, sampleTime(id)) : 0;
}

std::string ViewContext::samplePath(doc::SampleId id) const {
  for (const doc::SampleResolution& r : sampleRes_)
    if (r.id == id) return r.path;
  return {};
}

uint32_t ViewContext::relinkMissingSamples(std::string_view folder) {
  if (folder.empty()) return 0;
  const size_t wanted = missing_.size();
  const std::vector<doc::SampleRef> found = doc::relinkSamples(*store_.current(), missing_, folder, projectDir_);
  if (std::find(sampleFolders_.begin(), sampleFolders_.end(), folder) == sampleFolders_.end())
    sampleFolders_.emplace_back(folder);
  store_.relocateSamples(found);  // not an undo step
  refreshSamples();
  setStatus("Relinked " + std::to_string(found.size()) + " of " + std::to_string(wanted) +
            (wanted == 1 ? " missing sample" : " missing samples") +
            (missing_.empty() ? std::string() : " (" + std::to_string(missing_.size()) + " still missing)"));
  return static_cast<uint32_t>(found.size());
}

Status ViewContext::collectAllAndSave(const doc::CollectOptions& options) {
  if (collectWorker_) return Error{ErrorCode::InvalidArgument, "Collect All and Save is already running", {}};
  if (projectDir_.empty()) return Error{ErrorCode::InvalidArgument, "the project has no location yet (Save As)", {}};
  Result<doc::CollectPlan> plan = doc::planCollect(*store_.current(), projectDir_, sampleRes_);
  if (!plan) {
    setStatus("Collect All and Save: " + plan.error().message);
    return std::move(plan).error();
  }
  auto job = std::make_unique<CollectJob>();
  job->plan = std::move(*plan);
  job->dir = projectDir_;
  job->document = store_.serial();
  job->options = options;
  if (job->options.cancel == nullptr) job->options.cancel = &job->cancel;
  if (!post_ || job->plan.bytes == 0) {  // nothing to copy, or no UI thread to come back to: here
    job->result = doc::runCollect(job->plan, job->options);
    Status st = job->result;
    collectWorker_ = std::move(job);
    finishCollect();
    return st;
  }
  // The copy on a worker; progress to the status line at most every 50 ms; the end back on the UI thread.
  CollectJob* raw = job.get();
  const std::weak_ptr<char> life = life_;
  const UiPoster post = post_;
  const doc::CollectOptions user = options;
  raw->options.progress = [life, post, this, user, last = std::chrono::steady_clock::time_point{}](
                              uint64_t done, uint64_t total) mutable {
    if (user.progress) user.progress(done, total);
    const auto now = std::chrono::steady_clock::now();
    if (done < total && now - last < std::chrono::milliseconds(50)) return;
    last = now;
    post([life, this, done, total] {
      if (life.expired() || !collectWorker_) return;
      const int pct = total ? static_cast<int>(100.0 * static_cast<double>(done) / static_cast<double>(total)) : 100;
      setStatus("Collecting samples\xE2\x80\xA6 " + std::to_string(pct) + " %");
    });
  };
  collectWorker_ = std::move(job);
  raw->thread = std::thread([raw, life, post, this] {
    raw->result = doc::runCollect(raw->plan, raw->options);
    post([life, this] {
      if (!life.expired()) finishCollect();
    });
  });
  setStatus("Collecting samples\xE2\x80\xA6");
  return Ok{};
}

void ViewContext::finishCollect() {
  if (!collectWorker_) return;
  if (collectWorker_->thread.joinable()) collectWorker_->thread.join();
  std::unique_ptr<CollectJob> job = std::move(collectWorker_);
  if (!job->result) {
    setStatus("Collect All and Save failed: " + job->result.error().message);
    return;
  }
  if (projectDir_ != job->dir || store_.serial() != job->document) {  // Save As, New or Open meanwhile: that folder's file is not this project's to write
    setStatus("Collect All and Save: the project moved to another folder meanwhile. Run it again to collect the samples there");
    return;
  }
  store_.relocateSamples(doc::collectedRefs(*store_.current(), job->plan));
  if (Status s = saveProjectAs(job->dir); !s) return;  // the status line has the error
  size_t copied = 0;
  for (const doc::CollectItem& it : job->plan.items) copied += it.copy ? 1 : 0;
  refreshSamples();
  setStatus("Collected " + std::to_string(copied) + (copied == 1 ? " sample" : " samples") + " and saved " +
            projectName());
}

// --- dialogs --------------------------------------------------------------------------------------------

std::string untitledTakesText(size_t n) {
  return (n == 1 ? std::string("1 recording is") : std::to_string(n) + " recordings are") +
         " only in this untitled project (bounces included). Don't Save moves " + (n == 1 ? "it" : "them") + " to the Recycle Bin.";
}

std::string discardTakesText(size_t n) {
  if (n == 0) return "Discard moves the autosave to the Recycle Bin.";
  return "Discard moves " + std::to_string(n) + (n == 1 ? " recording" : " recordings") + " to the Recycle Bin.";
}

size_t ViewContext::unsavedRecordings() const {
  namespace fs = std::filesystem;
  if (!projectDir_.empty() || unsavedRecordingDir_.empty()) return 0;
  size_t n = 0;
  std::error_code ec;
  for (fs::recursive_directory_iterator it(pathFromUtf8(unsavedRecordingDir_), ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code fec;
    if (it->is_directory(fec)) {
      if (it->path().filename() == "cache") it.disable_recursion_pending();
      continue;
    }
    std::wstring ext = it->path().extension().wstring();
    for (wchar_t& c : ext) c = static_cast<wchar_t>(std::towlower(c));
    n += ext == L".wav" || ext == L".flac" ? 1 : 0;
  }
  return n > 0 && usedElsewhere_ && usedElsewhere_(unsavedRecordingDir_) ? 0 : n;
}

SaveChoice ViewContext::askSave() {
  const size_t n = unsavedRecordings();
  return n > 0 ? dialogs_->askSaveUntitled(projectName(), n) : dialogs_->askSaveChanges(projectName());
}

void ViewContext::guardUnsaved(std::function<void()> proceed) {
  if (!dialogs_ || !asksToLeave()) {
    proceed();
    return;
  }
  switch (askSave()) {
    case SaveChoice::Cancel: return;
    case SaveChoice::Discard: proceed(); return;
    case SaveChoice::Save: requestSave(std::move(proceed)); return;
  }
}

void ViewContext::requestNew() {
  if (tabs_ != nullptr) {  // TB.5
    tabs_->newTab();
    return;
  }
  guardUnsaved([this] {
    newProject();
    fitTimeWindow();  // BR22.L: (the default zoom)
  });
}

void ViewContext::requestOpen() {
  if (!dialogs_) {
    setStatus("Open: no file dialog available");
    return;
  }
  const auto ask = [this] {
    dialogs_->chooseProjectToOpen([this](std::string picked) {
      if (picked.empty()) return;
      if (tabs_ != nullptr) {  // TB.5
        if (isAlsPath(picked)) tabs_->importTab(std::move(picked));
        else tabs_->openTab(projectDirFromPickedPath(picked));
        return;
      }
      if (isAlsPath(picked)) {  // AL.1: a Live Set opens as a new project holding it
        if (importAbletonSetFile(picked, true)) fitTimeWindow();
        return;
      }
      if (openProject(projectDirFromPickedPath(picked)).ok()) fitTimeWindow();  // BR22.L
    });
  };
  if (tabs_ != nullptr) ask();
  else guardUnsaved(ask);
}

void ViewContext::requestImportAls() {
  if (!dialogs_) {
    setStatus("Import Ableton Set: no file dialog available");
    return;
  }
  const auto ask = [this] {
    dialogs_->chooseAbletonSet([this](std::string picked) {
      if (picked.empty()) return;
      if (tabs_ != nullptr) tabs_->importTab(std::move(picked));  // TB.5
      else if (importAbletonSetFile(picked, true)) fitTimeWindow();
    });
  };
  if (tabs_ != nullptr) ask();
  else guardUnsaved(ask);
}

bool ViewContext::importAbletonSetFile(const std::string& pathUtf8, bool asNewProject, doc::TrackId after) {
  auto r = importAbletonSet(*this, pathUtf8, asNewProject, after);
  if (!r) {
    setStatus("Import Ableton Set: " + r.error().message);
    return false;
  }
  lastImportReport_ = std::move(r->report);
  setStatus(std::move(r->status), StatusAction{"Report", [this] {
                std::string text;
                for (const std::string& l : lastImportReport_) text += l + "\n";
                if (dialogs_) dialogs_->showReport("Ableton Set import", text);
              }});
  return true;
}

void ViewContext::requestSave(std::function<void()> then, std::function<void()> not_) {
  if (projectDir_.empty()) {
    requestSaveAs(std::move(then), std::move(not_));
    return;
  }
  if (const std::function<void()>& next = saveProject().ok() ? then : not_; next) next();
}

void ViewContext::requestSaveAs(std::function<void()> then, std::function<void()> not_) {
  if (!dialogs_) {
    setStatus("Save As: no file dialog available");
    if (not_) not_();
    return;
  }
  dialogs_->chooseProjectToSave(projectName(), [this, then = std::move(then), not_ = std::move(not_)](std::string picked) {
    const bool saved = !picked.empty() && saveProjectAs(projectDirFromPickedPath(picked)).ok();
    if (const std::function<void()>& next = saved ? then : not_; next) next();
  });
}

bool ViewContext::confirmQuit(std::function<void()> quitAfterSave) {
  if (askToLeave(std::move(quitAfterSave)) == Leave::Stay) return false;
  leave();
  return true;
}

ViewContext::Leave ViewContext::askToLeave(std::function<void()> again) {
  if (!dialogs_ || !asksToLeave()) return Leave::Saved;
  switch (askSave()) {
    case SaveChoice::Cancel: return Leave::Stay;
    case SaveChoice::Discard: return Leave::Unsaved;
    case SaveChoice::Save:
      if (!projectDir_.empty()) return saveProject().ok() ? Leave::Saved : Leave::Stay;
      requestSaveAs(std::move(again));
      return Leave::Stay;
  }
  return Leave::Stay;
}

void ViewContext::leave() {  // T6.7b: an untitled project left behind takes its recordings with it
  if (projectDir_.empty()) discardUnsaved(unsavedRecordingDir_, false);  // the store still holds that document
}

// --- undo -----------------------------------------------------------------------------------------------

ViewSteps* ViewContext::stepsInFocus() const {
  const auto at = std::find_if(viewSteps_.begin(), viewSteps_.end(), [](const ViewSteps* s) { return s->view().hasFocus(); });
  return at != viewSteps_.end() ? *at : nullptr;
}

bool ViewContext::canUndo() const {
  const ViewSteps* v = stepsInFocus();
  return v == nullptr ? store_.canUndo() : !store_.inGesture() && !v->view().held() && (v->undoes() || store_.canUndo());
}

bool ViewContext::canRedo() const {
  const ViewSteps* v = stepsInFocus();
  return !store_.inGesture() && (store_.history().canRedo() || (v != nullptr && v->redoes())) && (v == nullptr || !v->view().held());
}

std::string_view ViewContext::undoLabel() const {
  const ViewSteps* v = stepsInFocus();
  return v != nullptr && v->undoes() ? v->undoName() : store_.undoLabel();
}

std::string_view ViewContext::redoLabel() const {
  const ViewSteps* v = stepsInFocus();
  return v != nullptr && v->redoes() ? v->redoName() : store_.history().redoLabel();
}

bool ViewContext::undo() {
  ViewSteps* v = stepsInFocus();
  if (v == nullptr) return undoEdit();
  if (!canUndo()) return false;
  if (!v->undoes()) return undoEdit();
  const std::string label(v->undoName());
  v->undo();
  setStatus(undoStatus_ = "Undo " + label);
  return true;
}

bool ViewContext::redo() {
  ViewSteps* v = stepsInFocus();
  if (v == nullptr) return redoEdit();
  (void)settledDoc();  // (what is still being worked out is newer than all that was undone before it)
  if (!canRedo()) return false;
  if (!v->redoes()) return redoEdit();
  const std::string label(v->redoName());
  v->redo();
  setStatus(undoStatus_ = "Redo " + label);
  return true;
}

bool ViewContext::undoEdit() {
  const std::string label(store_.undoLabel());
  if (!store_.undo()) return false;
  setStatus(undoStatus_ = "Undo " + label);
  return true;
}

bool ViewContext::redoEdit() {
  const std::string label(store_.history().redoLabel());
  if (!store_.redo()) return false;
  setStatus(undoStatus_ = "Redo " + label);
  return true;
}

// --- transport ------------------------------------------------------------------------------------------

void ViewContext::togglePlay() {
  if (transport_.playhead().playing)
    transport_.stop();
  else
    transport_.play(startMarker_);
  notify(view_change::kTransport);
}

void ViewContext::play() {
  transport_.play(startMarker_);
  notify(view_change::kTransport);
}

void ViewContext::continuePlayback() {
  if (transport_.playhead().playing) return;
  transport_.continuePlayback();
  notify(view_change::kTransport);
}

void ViewContext::record() {  // T6.6; T6.7: while playing it records from the playhead, while recording it ends
  if (transport_.playhead().countingIn) transport_.stop();
  else transport_.record(startMarker_);  // stopped: count-in, play, record; playing: record here; recording: off
  notify(view_change::kTransport);
}

void ViewContext::captureMidi() {  // T6.9
  if (!transport_.captureMidi(startMarker_)) setStatus("Capture MIDI: nothing was played on an armed or monitored track");
  else if (const std::string n = transport_.captureNote(); !n.empty()) setStatus("Captured MIDI: " + n);  // BR.AN
  else setStatus("Captured MIDI");
}

void ViewContext::stopButton() {
  if (transport_.playhead().playing) {
    transport_.stop();
  } else {
    startMarker_ = 0;
    transport_.locate(0);
  }
  notify(view_change::kTransport);
}

void ViewContext::setStartMarker(Ticks t) {
  if (t == startMarker_) return;
  startMarker_ = t;
  notify(view_change::kTransport);
}

void ViewContext::placeStart(Ticks t) {
  startMarker_ = std::max<Ticks>(0, t);
  if (!transport_.playhead().playing) transport_.locate(startMarker_);
  notify(view_change::kTransport);
}

void ViewContext::startAtRange(TickRange r) {
  if (const Ticks t = std::max<Ticks>(0, r.start); t != startMarker_) placeStart(t);
}

void ViewContext::jumpTo(Ticks t) {
  startMarker_ = std::max<Ticks>(0, t);
  transport_.locate(startMarker_);
  notify(view_change::kTransport);
}

void ViewContext::playFrom(Ticks t) {
  startMarker_ = std::max<Ticks>(0, t);
  if (transport_.playhead().playing) transport_.locate(startMarker_);
  else transport_.play(startMarker_);
  notify(view_change::kTransport);
}

void ViewContext::setFollow(bool on) {
  if (on == follow_) return;
  follow_ = on;
  notify(view_change::kTransport);
}

void ViewContext::setTimeWindow(double start, double span) {
  if (!std::isfinite(start) || !std::isfinite(span)) return;
  TimeWindow w{std::clamp(start, 0.0, static_cast<double>(doc::kMaxTicks / 2)), std::clamp(span, kMinTimeSpan, kMaxTimeSpan)};
  if (w == window_) return;
  window_ = w;
  notify(view_change::kTimeWindow);
}

void ViewContext::fitTimeWindow() {
  const doc::Project& p = *store_.current();
  Ticks end = 0;
  const auto reach = [&end](const std::vector<doc::ClipSlot>& clips) {
    for (const doc::ClipSlot& c : clips) end = std::max(end, c.end());
  };
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
    reach(t.clips);
    for (const doc::TakeLanePtr& l : t.takes) reach(l->clips);
  });
  if (p.locators && !p.locators->empty()) end = std::max(end, p.locators->back().tick);
  const double span = static_cast<double>(end) * kFitMargin;
  if (span > static_cast<double>(p.timeline->sigMap.barToTicks(kFitBars))) {
    setTimeWindow(0.0, span);
    fittedWindow_ = window_;
    return;
  }
  fittedWindow_ = {};
  if (window_ == TimeWindow{}) return;
  window_ = {};
  notify(view_change::kTimeWindow);
}

// --- grid -----------------------------------------------------------------------------------------------

void ViewContext::setGrid(const GridSpec& g) {
  if (g == grid_) return;
  grid_ = g;
  notify(view_change::kGrid);
  ViewPrefs p = viewPrefs_;  // GZ.1
  p.grid = g;
  p.grid.snap = true;
  p.grid.off = false;
  setViewPrefs(p);
}

void ViewContext::setResolvedGrid(std::optional<GridDivision> d, std::string_view trackGrid, const void* reporter) {
  gridReporter_ = reporter;
  if (d == resolvedGrid_ && trackGrid == trackGrid_) return;
  resolvedGrid_ = d;
  trackGrid_ = trackGrid;
  notify(view_change::kGrid);
}

doc::GrooveLayer ViewContext::grooveLayer(doc::GrooveId t, const doc::GrooveLayers* section) const noexcept {
  for (const auto& [id, l] : grooveLayers_)
    if (id == t.value) return l;
  if (section != nullptr && section->beat.period < 2 && section->bar.period >= 2) return doc::GrooveLayer::Bar;
  return doc::GrooveLayer::Beat;
}

void ViewContext::setGrooveLayer(doc::GrooveId t, doc::GrooveLayer l) {
  for (auto& [id, cur] : grooveLayers_)
    if (id == t.value) {
      if (cur == l) return;
      cur = l;
      ++grooveLayerSerial_;
      notify(view_change::kGrid);
      return;
    }
  grooveLayers_.emplace_back(t.value, l);
  ++grooveLayerSerial_;
  notify(view_change::kGrid);
}

void ViewContext::followGrooveLayer(doc::GrooveId t, const doc::GrooveLayers& section) {
  const doc::GrooveLayer cur = grooveLayer(t, &section);
  const doc::GrooveLayer other = cur == doc::GrooveLayer::Bar ? doc::GrooveLayer::Beat : doc::GrooveLayer::Bar;
  if (doc::grooveLayer(section, cur).period < 2 && doc::grooveLayer(section, other).period >= 2) setGrooveLayer(t, other);
}

std::string ViewContext::gridLabel() const {
  std::string s;
  char buf[32];
  if (grid_.off) {
    s = "Off";
  } else if (!trackGrid_.empty()) {  // GM.2: the track's groove section declares the grid
    s = trackGrid_;
  } else if (resolvedGrid_) {
    s.assign(buf, formatGridDivision(*resolvedGrid_, buf));
    if (grid_.mode == GridMode::Adaptive && grid_.snap) (s += ' ') += adaptiveLevelName(grid_.level);  // GZ.1
  } else if (grid_.mode == GridMode::Fixed) {
    GridDivision d;
    if (grid_.fixedExp >= 0)
      d.denominator = 1 << grid_.fixedExp;
    else
      d.bars = 1 << -grid_.fixedExp;
    d.tuplet = grid_.tuplet;
    s.assign(buf, formatGridDivision(d, buf));
  } else {
    s = "Adaptive (";
    s += adaptiveLevelName(grid_.level);
    s += ')';
    if (grid_.tuplet != 1) {
      std::snprintf(buf, sizeof buf, " %u-tuplet", static_cast<unsigned>(grid_.tuplet));
      s += buf;
    }
  }
  if (!grid_.off && !grid_.snap) s += " \xC2\xB7 Snap off";
  return s;
}

// --- tools and the clip view -----------------------------------------------------------------------------

void ViewContext::setDrawMode(bool on) {
  if (on == drawMode_) return;
  drawMode_ = on;
  setStatus(on ? "Draw Mode on" : "Draw Mode off");
  notify(view_change::kTool);
}

// ---- VP.9: MIDI Map mode ----

void ViewContext::setMidiMapMode(bool on) {
  if (on == midiMapMode_) return;
  midiMapMode_ = on;
  midiMapTarget_.reset();
  learnOnce_ = false;
  learnValues_.clear();
  transport_.setMidiLearn(on);
  setStatus(on ? "MIDI Map: click a control, then move a controller (Delete removes its mapping); Esc or Ctrl+M ends."
               : "MIDI Map off");
  notify(view_change::kMidiMap);
}

std::string ViewContext::mappingTargetName(const doc::ControlMapping& m) const {  // MM.1
  const doc::Snapshot& d = doc();
  if (!d) return m.param;
  return paramName(*d, m.target, deviceLibrary());
}

void ViewContext::setMidiMapTarget(std::optional<MidiMapTarget> t) {
  if (t == midiMapTarget_) return;
  midiMapTarget_ = std::move(t);
  learnValues_.clear();
  if (midiMapTarget_) {
    const std::string name = doc() ? paramName(*doc(), midiMapTarget_->ref, deviceLibrary()) : midiMapTarget_->param;
    const doc::ControlMapping* m = doc::findControlMapping(*doc(), midiMapTarget_->ref);
    setStatus(m != nullptr ? "MIDI Map: " + name + " \xE2\x86\x90 " + doc::controlSourceLabel(*m) +
                                 " (move a controller to remap it; Delete removes it)"
                           : "MIDI Map: move a controller to map " + name);
  }
  notify(view_change::kMidiMap);
}

void ViewContext::learnOnce(MidiMapTarget t) {  // MM.1
  if (midiMapMode_) {  // in the mode a learn is a pick
    setMidiMapTarget(std::move(t));
    return;
  }
  learnOnce_ = true;
  midiMapTarget_ = std::move(t);
  learnValues_.clear();
  transport_.setMidiLearn(true);
  const std::string name = doc() ? paramName(*doc(), midiMapTarget_->ref, deviceLibrary()) : midiMapTarget_->param;
  setStatus("MIDI Learn: move a controller to map " + name + " (Esc cancels)");
  notify(view_change::kMidiMap);
}

void ViewContext::cancelLearnOnce() {  // MM.1
  if (!learnOnce_) return;
  learnOnce_ = false;
  midiMapTarget_.reset();
  transport_.setMidiLearn(false);
  setStatus("MIDI Learn cancelled");
  notify(view_change::kMidiMap);
}

bool ViewContext::cancelMidiMapping() {  // MM.2
  if (learnOnce_) cancelLearnOnce();
  else if (midiMapMode_) setMidiMapMode(false);
  else return false;
  return true;
}

bool ViewContext::midiLearned(const LearnedControl& c) {
  if ((!midiMapMode_ && !learnOnce_) || !midiMapTarget_) return false;
  const doc::ParamRef ref = midiMapTarget_->ref;
  doc::ControlMapping m = doc::controlMappingFor(ref, midiMapTarget_->param, c.port, c.channel, c.source, c.number);
  const doc::ControlMapping* old = doc::findControlMapping(*doc(), ref);
  if (old != nullptr) {  // a remap keeps the range, takeover and encoding
    m.min = old->min;
    m.max = old->max;
    m.takeover = old->takeover;
    m.encoding = old->encoding;
  }
  // MM.1: a relative encoder sends the same small step again and again while it turns (an absolute knob never repeats a
  // value: it sends on change): two equal values in a row, every value in a relative band, decide it.
  if (c.source == doc::ControlSourceKind::Cc) {
    const std::string key = c.port + "|" + std::to_string(c.channel) + "|" + std::to_string(c.number);
    if (key != learnKey_) learnValues_.clear();
    learnKey_ = key;
    learnValues_.push_back(c.value);
    if (learnValues_.size() > 8) learnValues_.erase(learnValues_.begin());
    bool repeat = false;
    for (size_t i = 1; i < learnValues_.size(); ++i) repeat |= learnValues_[i] == learnValues_[i - 1];
    auto all = [&](auto in) { return std::all_of(learnValues_.begin(), learnValues_.end(), in); };
    if (repeat && learnValues_.size() >= 3) {
      if (all([](uint8_t v) { return (v >= 1 && v <= 15) || (v >= 113 && v <= 127); }))
        m.encoding = doc::ControlEncoding::TwosComplement;
      else if (all([](uint8_t v) { return v >= 49 && v <= 79 && v != 64; }))
        m.encoding = doc::ControlEncoding::BinaryOffset;
    }
  }
  const bool same = old != nullptr && *old == m;  // already so (a controller moved in map mode): no command
  if (!same) {
    if (Status s = store().dispatch(doc::SetControlMapping{m}); !s) {
      setStatus("MIDI Map: " + s.error().message);
      return false;
    }
    const char* enc = m.encoding == doc::ControlEncoding::TwosComplement ? " (relative encoder)"
                      : m.encoding == doc::ControlEncoding::BinaryOffset ? " (relative encoder, offset)"
                                                                         : "";
    setStatus((learnOnce_ ? "MIDI Learn: " : "MIDI Map: ") + doc::controlSourceLabel(m) + enc + " \xE2\x86\x92 " +
              mappingTargetName(m));
  }
  // One learn: done — a CC after a few values (they tell a relative encoder; the same source again is no new command).
  bool ended = false;
  if (learnOnce_ && (c.source != doc::ControlSourceKind::Cc || learnValues_.size() >= 4)) {
    learnOnce_ = false;
    midiMapTarget_.reset();
    transport_.setMidiLearn(false);
    ended = true;
  }
  if (!same || ended) notify(view_change::kMidiMap);
  return true;
}

bool ViewContext::removePickedMapping() {
  if (!midiMapTarget_) return false;
  const doc::ParamRef ref = midiMapTarget_->ref;
  const doc::ControlMapping* m = doc::findControlMapping(*doc(), ref);
  if (m == nullptr) return false;
  const std::string name = mappingTargetName(*m);
  if (Status s = store().dispatch(doc::RemoveControlMapping{ref}); !s) return false;
  setStatus("MIDI Map: mapping of " + name + " removed");
  notify(view_change::kMidiMap);
  return true;
}

void ViewContext::setDetailClip(const doc::ClipRef& clip, std::optional<Ticks> at) {
  if (at) detailFocus_ = {clip, std::max<Ticks>(0, *at), detailFocus_.serial + 1};
  // PR.1: in Floating mode a note clip goes to the floating editor (also the one already set: a click on it after its
  // window was closed opens it again); the detail view keeps the device chain, and is not popped open for it.
  const bool floats = clipFloats(clip);
  if (clip.track == detailClip_.track && clip.clip == detailClip_.clip) {
    if (at) notify(view_change::kDetailClip);
    if (floats) (void)openFloatingClip(clip, false);
    return;
  }
  detailClip_ = clip;
  if (floats) {
    notify(view_change::kDetailClip);
    (void)openFloatingClip(clip, false);
    return;
  }
  if (detailAuto_ && clip.clip.valid() && !detailVisible_) {
    detailAuto_ = false;
    detailVisible_ = true;
    notify(view_change::kDetailClip | view_change::kLayout);
    return;
  }
  notify(view_change::kDetailClip);
}

bool ViewContext::openProjectCircuit(doc::TrackId track, doc::DeviceId device) {
  if (!track.valid() && device.valid()) {
    const doc::DeviceLoc loc = doc::findDevice(*doc(), device);
    if (loc.track != nullptr) track = loc.track->id;
  }
  if (!track.valid() || doc::findTrackPtr(*doc(), track) == nullptr) {
    setStatus(device.valid() ? "No such device" : "No track to show in the circuit view (select one first)");
    return false;
  }
  if (!circuitOpener_) {
    setStatus("The project circuit view is not available here");
    return false;
  }
  return circuitOpener_(track, device);
}

void ViewContext::setModulationFocus(std::vector<doc::WireId> wires) {  // MD.1
  std::sort(wires.begin(), wires.end());
  wires.erase(std::unique(wires.begin(), wires.end()), wires.end());
  if (wires == modFocus_) return;
  modFocus_ = std::move(wires);
  ++modFocusSerial_;
  notify(view_change::kModFocus);
}

void ViewContext::setSelectedTrack(doc::TrackId t) { setSelectedTracks({}, t); }

void ViewContext::setSelectedTracks(std::vector<doc::TrackId> tracks, doc::TrackId one) {
  if (tracks.empty() && one.valid()) tracks = {one};
  if (!one.valid() && !tracks.empty()) one = tracks.front();
  const bool other = one != selectedTrack_;
  if (!other && tracks == selectedTracks_) return;
  selectedTrack_ = one;
  selectedTracks_ = std::move(tracks);
  notify(view_change::kSelection);
  if (other) syncAutoArm();
}

void ViewContext::workOnTrack(doc::TrackId t) {
  if (coveredBy(*doc(), selectedTracks_, t)) setSelectedTracks(selectedTracks_, t);
  else setSelectedTrack(t);
}

// --- KB.1: the computer keyboard's track, layout and Live's arm on select ---------------------------------

namespace {
// The MIDI tracks live input can reach: active, under active groups (ProjectLink routes no others) and not frozen
// (FZ.3: a frozen track records nothing). An arm anywhere else listens to nothing, so it neither takes the keyboard
// nor stops auto-arm.
template <class F>
void eachListening(const std::vector<doc::TrackPtr>& list, F& f) {
  for (const doc::TrackPtr& t : list) {
    if (!t->active) continue;
    if (t->kind == doc::TrackKind::Midi && !t->frozen) f(*t);
    if (t->kind == doc::TrackKind::Group) eachListening(t->children, f);
  }
}
}  // namespace

void ViewContext::syncAutoArm() {
  const doc::Project& p = *store_.current();
  doc::TrackId want;
  bool selListens = false, anyArmed = false;
  auto visit = [&](const doc::Track& t) {
    selListens = selListens || t.id == selectedTrack_;
    anyArmed = anyArmed || t.mixer.arm;
  };
  eachListening(p.tracks, visit);
  if (selListens && !anyArmed) want = selectedTrack_;
  if (want == autoArm_) return;
  autoArm_ = want;
  transport_.setAutoArm(want.value);
  notify(view_change::kKeyboard);  // the arm buttons
}

doc::TrackId ViewContext::keyboardTrack() const {
  if (autoArm_.valid()) return autoArm_;
  const doc::Project& p = *store_.current();
  const doc::Track* sel = selectedTrack_.valid() ? doc::findTrackPtr(p, selectedTrack_) : nullptr;
  doc::TrackId first;
  bool selArmed = false;
  auto visit = [&](const doc::Track& t) {
    if (!t.mixer.arm) return;
    selArmed = selArmed || t.id == selectedTrack_;
    if (!first.valid()) first = t.id;
  };
  eachListening(p.tracks, visit);
  if (selArmed) return selectedTrack_;
  if (first.valid()) return first;
  return sel && sel->kind == doc::TrackKind::Midi ? sel->id : doc::TrackId{};
}

ComputerKeyboard::Layout ViewContext::keyboardLayout() {
  const doc::TrackId id = keyboardTrack();
  if (!id.valid()) return {};
  const doc::Project& p = *store_.current();
  const std::optional<doc::TrackPath> path = doc::findTrack(p, id);
  if (!path) return {};
  const doc::Track& t = doc::trackAt(p, *path);
  // A 12-TET key map counts semitones (ProjectLink's keyboard table): the piano layout whatever the tuning.
  if (t.noteInput.keyMap == doc::InputKeyMap::TwelveTetNearest || t.noteInput.keyMap == doc::InputKeyMap::TwelveTetHz)
    return {};
  const doc::TuningDef* def = doc::effectiveTuning(p, *path, liveClipOf(t).clip);  // KB.2: its live clip's tuning
  if (!def) return {};
  if (!keyboardDef_ || !(*keyboardDef_ == *def)) {  // built once per definition (a key press compares, no build)
    Result<tuning::Tuning> built = doc::buildTuning(*def);
    keyboardDef_ = *def;
    keyboardDegrees_ = built.ok() ? doc::degreesPerEquave(*built) : 0;
  }
  if (keyboardDegrees_ <= 0 || keyboardDegrees_ == 12) return {};
  return {false, static_cast<int32_t>(std::min<int64_t>(keyboardDegrees_, int64_t{1} << 20))};
}

doc::ClipRef ViewContext::liveEditedClip() const noexcept {
  if (viewPrefs_.floatingClipEditor && floatingClip_.clip.valid()) return floatingClip_;  // PR.1
  return detailVisible_ && detailMode_ == DetailMode::Clip ? detailClip_ : doc::ClipRef{};
}

// --- PR.1: the floating clip editor ---------------------------------------------------------------------------------

bool ViewContext::clipFloats(const doc::ClipRef& clip) const {
  const bool notes = viewPrefs_.floatingClipEditor, audio = sampleZooms() && !sampleDocked_;
  if ((!notes && !audio) || !clip.clip.valid()) return false;
  const doc::Track* t = doc::findTrackPtr(*doc(), clip.track);
  const int32_t i = t ? doc::findClipIndex(*t, clip.clip) : -1;
  return i >= 0 && (t->clips[static_cast<size_t>(i)].isAudio() ? audio : notes);
}

void ViewContext::setSampleDocked(bool on) {
  if (on == sampleDocked_) return;
  sampleDocked_ = on;
  notify(view_change::kLayout);
}

bool ViewContext::openFloatingClip(const doc::ClipRef& clip, bool focus) {
  if (!clipFloats(clip)) return false;
  if (focus) setClipWindowOpen(true);  // ZW.6: a double-click asks for it
  const doc::Track* t = doc::findTrackPtr(*doc(), clip.track);
  if (t->clips[static_cast<size_t>(doc::findClipIndex(*t, clip.clip))].isAudio()) {  // ZW.1: the selection opens its window
    if (focus) sampleZoom_->focus();
    return true;
  }
  return clipEditorOpener_ && clipEditorOpener_(clip, focus);
}

bool ViewContext::clipWindowShown() const {
  return std::any_of(std::begin(editorShown_), std::end(editorShown_), [](const std::function<bool()>& f) { return f && f(); });
}

void ViewContext::setClipWindowOpen(bool on) {
  ViewPrefs p = viewPrefs_;
  p.clipWindowOpen = on;
  setViewPrefs(p);
}

void ViewContext::toggleClipWindow() {
  if (clipWindowShown()) return setClipWindowOpen(false);
  setClipWindowOpen(true);
  const doc::Track* t = doc::findTrackPtr(*doc(), detailClip_.track);
  const int32_t i = t ? doc::findClipIndex(*t, detailClip_.clip) : -1;
  const bool notes = i >= 0 && !t->clips[static_cast<size_t>(i)].isAudio();
  if (notes && viewPrefs_.floatingClipEditor) return void(openFloatingClip(detailClip_, false));
  if (!sampleZooms()) return setStatus("Click a MIDI clip to open its editor");
  sampleZoom_->want();
  if (sampleSync_) sampleSync_();
}

void ViewContext::addClipView(ClipView* v) {
  if (std::find(clipViews_.begin(), clipViews_.end(), v) != clipViews_.end()) return;
  clipViews_.push_back(v);
  if (activeClipView_ == nullptr) activeClipView_ = v;
}

void ViewContext::removeClipView(ClipView* v) {
  std::erase(clipViews_, v);
  if (activeClipView_ == v) activeClipView_ = clipViews_.empty() ? nullptr : clipViews_.front();
}

void ViewContext::setActiveClipView(ClipView* v) noexcept {
  if (v == nullptr || std::find(clipViews_.begin(), clipViews_.end(), v) != clipViews_.end()) activeClipView_ = v;
}

void ViewContext::audition(float hz, float velocity, float durationMs, doc::ClipRef clip, std::optional<int64_t> degree) {
  transport_.auditionHz(hz, velocity, durationMs);
  lastAudition_ = {lastAudition_.serial + 1, static_cast<double>(hz), durationMs, clip, degree, false};
  notify(view_change::kLiveNotes);
}

void ViewContext::releaseAuditions() {
  transport_.releaseAuditions();
  if (lastAudition_.serial == 0 || lastAudition_.released) return;
  lastAudition_.released = true;
  notify(view_change::kLiveNotes);
}

Ticks ViewContext::liveClipAt() {
  const PlayheadSnapshot ph = transport_.playhead();
  return ph.playing ? ph.tick : startMarker_;
}

doc::LiveClip ViewContext::liveClipOf(const doc::Track& t) {
  const doc::ClipRef e = liveEditedClip();
  return doc::liveClip(t, e.track == t.id ? e.clip : doc::ClipId{}, liveClipAt());
}

// --- layout ---------------------------------------------------------------------------------------------

void ViewContext::setDetailVisible(bool v) {
  detailAuto_ = false;
  if (v == detailVisible_) return;
  detailVisible_ = v;
  notify(view_change::kLayout);
}

void ViewContext::setDetailMode(DetailMode m) {
  if (m == DetailMode::Device && shelved_.deviceView) return;  // SV.1
  detailAuto_ = false;
  if (m == detailMode_ && detailVisible_) return;
  detailMode_ = m;
  detailVisible_ = true;
  notify(view_change::kLayout);
}

void ViewContext::toggleClipDevice() {
  if (shelved_.deviceView) return;  // SV.1
  detailAuto_ = false;
  if (!detailVisible_) {
    detailVisible_ = true;
    notify(view_change::kLayout);
    return;
  }
  setDetailMode(detailMode_ == DetailMode::Clip ? DetailMode::Device : DetailMode::Clip);
}

void ViewContext::setBrowserVisible(bool v) {
  if (v == browserVisible_) return;
  browserVisible_ = v;
  notify(view_change::kLayout);
}

void ViewContext::setTuningsVisible(bool v) {
  if (v == tuningsVisible_) return;
  tuningsVisible_ = v;
  notify(view_change::kLayout);
}

void ViewContext::setStatus(std::string text) {
  // FZ.3: a command apply refused for a frozen track offers its Unfreeze when the track is plain to see.
  if (text.find(doc::kFrozenRefusal) != std::string::npos) {
    const doc::Project& p = *store_.current();
    doc::TrackId blame;
    if (const doc::Track* sel = selectedTrack_.valid() ? doc::findTrackPtr(p, selectedTrack_) : nullptr; sel && sel->frozen) {
      blame = sel->id;
    } else {
      uint32_t n = 0;
      doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track*) {
        if (t.frozen && n++ == 0) blame = t.id;
      });
      if (n != 1) blame = {};
    }
    if (blame.valid()) {
      setStatus(std::move(text), StatusAction{"Unfreeze", [this, t = blame] {
                                                const doc::TrackId one[1] = {t};
                                                (void)setTracksFrozen(one, false);
                                              }});
      return;
    }
    if (text.find("Unfreeze Track") == std::string::npos) text += " (track menu: Unfreeze Track)";
  }
  setStatus(std::move(text), StatusAction{});
}

void ViewContext::setStatus(std::string text, StatusAction action) {
  const bool hadAction = static_cast<bool>(statusAction_);
  statusAction_ = std::move(action);
  if (text == status_ && !hadAction && !statusAction_) return;
  status_ = std::move(text);
  notify(view_change::kStatus);
}

StatusAction ViewContext::actionButton(std::string label, std::string_view actionId) {
  return StatusAction{std::move(label), [this, id = std::string(actionId)] {
                        if (const ui::ActionIndex a = actions_.find(id); a != ui::kNoAction) (void)actions_.invoke(a);
                      }};
}

void ViewContext::noteAudioStatus() {
  if (audioPrefs_ == nullptr) return;
  const AudioStatus st = audioPrefs_->status();
  const int state = static_cast<int>(st.state);
  if (state == audioState_) return;
  const int before = std::exchange(audioState_, state);
  if (st.state == AudioStatus::State::NoDevice)
    setStatus("No audio device: the engine runs silently" + (st.message.empty() ? std::string() : " (" + st.message + ")") +
                  ". Choose a device in Preferences > Audio",
              actionButton("Audio Settings\xE2\x80\xA6", "app.preferences"));
  else if (st.state == AudioStatus::State::Running && before == static_cast<int>(AudioStatus::State::NoDevice))
    setStatus("Audio device running: " + st.deviceName);
}

void ViewContext::runStatusAction() {
  StatusAction a = std::move(statusAction_);
  statusAction_ = {};
  notify(view_change::kStatus);
  if (a.run) a.run();
}

// ---- FZ.4: render edits -----------------------------------------------------------------------------------------

bool ViewContext::startRenderEdit(const RenderEditJob& job) {
  if (renderEdits_ != nullptr) return renderEdits_->start(job);
  const char* what = job.kind == RenderEditJob::Kind::Flatten  ? "Flatten"
                     : job.kind == RenderEditJob::Kind::Bounce ? "Bounce to New Track"
                                                               : "Consolidate";
  setStatus(std::string(what) + ": rendering needs the audio engine");
  return false;
}

// ---- FZ.3: frozen tracks ------------------------------------------------------------------------------------

void ViewContext::setFreezeSource(FreezeSource source) {
  freezeSource_ = std::move(source);
  freezeDirty_ = true;
  freezeGen_ = 0;
  (void)pollFreeze();
  ++freezeSerial_;
  notify(view_change::kFreeze);
  renders_->tell();
}

bool ViewContext::pollFreeze() {
  const uint64_t gen = freezeSource_.generation ? freezeSource_.generation() : 0;
  if (!freezeDirty_ && gen == freezeGen_) return false;
  freezeDirty_ = false;
  freezeGen_ = gen;
  std::vector<std::pair<uint32_t, FreezeView>> now;
  bool busy = false;
  doc::forEachTrack(*store_.current(), [&](const doc::Track& t, const doc::Track*) {
    if (!t.frozen) return;
    FreezeView v = freezeSource_.status ? freezeSource_.status(t.id) : FreezeView{};
    // Frozen but not reported yet (the link plans it after this document change): poll until it is.
    busy = busy || (freezeSource_.status && (v.state == FreezeView::State::Rendering || v.state == FreezeView::State::None));
    now.emplace_back(t.id.value, std::move(v));
  });
  std::sort(now.begin(), now.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  freezeBusy_ = busy;
  if (now == freezeStatus_) return false;
  freezeStatus_ = std::move(now);
  ++freezeSerial_;
  notify(view_change::kFreeze);
  renders_->tell();
  return true;
}

const FreezeView& ViewContext::freezeStatus(doc::TrackId track) const noexcept {
  static const FreezeView kNone;
  const auto it = std::lower_bound(freezeStatus_.begin(), freezeStatus_.end(), track.value,
                                   [](const auto& e, uint32_t id) { return e.first < id; });
  return it != freezeStatus_.end() && it->first == track.value ? it->second : kNone;
}

std::function<uint32_t(doc::TrackId)> ViewContext::frozenSlotOf() const {
  if (!freezeSource_.slot || freezeStatus_.empty()) return {};
  return freezeSource_.slot;
}

bool ViewContext::setTracksFrozen(std::span<const doc::TrackId> tracks, bool frozen) {
  const doc::Project& p = *store_.current();
  doc::Batch b;
  b.label = frozen ? "Freeze Track" : "Unfreeze Track";
  std::vector<doc::TrackId> disarm;
  for (const doc::TrackId id : tracks) {
    const doc::Track* t = doc::findTrackPtr(p, id);
    if (t == nullptr || t->kind == doc::TrackKind::Master || t->kind == doc::TrackKind::Return) continue;
    if (frozen) {  // recording into a frozen track is refused at commit: its members are disarmed in the same step
      auto walk = [&](auto& self, const doc::Track& m) -> void {
        if (m.mixer.arm && (m.kind == doc::TrackKind::Midi || m.kind == doc::TrackKind::Audio)) disarm.push_back(m.id);
        for (const doc::TrackPtr& c : m.children) self(self, *c);
      };
      walk(walk, *t);
    }
    b.commands.emplace_back(doc::SetTrackFrozen{id, frozen});
  }
  if (b.commands.empty()) {
    setStatus(std::string(frozen ? "Freeze Track" : "Unfreeze Track") + ": only MIDI and audio tracks (or groups of them)");
    return false;
  }
  for (const doc::TrackId id : disarm) b.commands.insert(b.commands.begin(), doc::SetTrackArm{id, false});
  const doc::Snapshot before = store_.current();
  if (Status s = store_.dispatch(doc::Command(std::move(b))); !s) {
    setStatus(std::string(frozen ? "Freeze Track" : "Unfreeze Track") + ": " + s.error().message);
    return false;
  }
  if (store_.current() == before) return false;
  setStatus(frozen ? "Frozen: the track plays its render (Unfreeze Track to edit it)" : "Unfrozen: the track plays live");
  return true;
}

void ViewContext::refuseFrozen(doc::TrackId track) {
  setStatus(std::string(doc::kFrozenRefusal), StatusAction{"Unfreeze", [this, track] {
                                                 const doc::TrackId one[1] = {track};
                                                 (void)setTracksFrozen(one, false);
                                               }});
}

// --- automation override (T3.15) ---------------------------------------------------------------------------

// ---- automation recording (AR.1) ----------------------------------------------------------------------------------

std::optional<Ticks> ViewContext::recordTick(const doc::Project& p) {
  if (!p.record.automationArm) return std::nullopt;
  const std::optional<Ticks> t = transport_.recordingTick();
  if (!t || (p.punch.enabled && (*t < p.punch.in || *t >= p.punch.out))) return std::nullopt;
  return t;
}

double ViewContext::recordTolerance(const doc::Project& p, const doc::ParamRef& r) noexcept {
  switch (r.kind) {
    case doc::ParamKind::TrackVolume:
    case doc::ParamKind::TrackSend: return 0.1;
    case doc::ParamKind::TrackPan: return 0.005;
    case doc::ParamKind::TuningReference: return 0.01;
    case doc::ParamKind::TuningEquave:
    case doc::ParamKind::MosGenerator:
    case doc::ParamKind::MosPeriod:
    case doc::ParamKind::MosStretch: return 0.05;
    case doc::ParamKind::GrooveHardness:  // GL.7
    case doc::ParamKind::GrooveSwing: return 0.005;
    case doc::ParamKind::DeviceParam:
    case doc::ParamKind::WireAmount: {
      const doc::ParamRange g = editRange(p, r);
      return std::isfinite(g.max - g.min) ? 0.002 * (g.max - g.min) : 0.0;
    }
    default: return 0.0;
  }
}

// A Param change while recording: a sample of the parameter's touch (a new touch when none is held). False when `r`
// cannot have a lane (it is then an ordinary hand-made change).
bool ViewContext::recordTouch(const doc::StoreEvent& e, const doc::ParamRef& r, Ticks tick) {
  if (!paramValid(*e.after, r)) return false;
  const doc::DeviceLibrary* lib = deviceLibrary();
  auto it = std::find_if(autoTakes_.begin(), autoTakes_.end(), [&](const AutoTake& t) { return t.rec.param == r; });
  if (it == autoTakes_.end()) {
    AutoTake t;
    t.rec.param = r;
    t.rec.paramName = doc::deviceParamNameOf(*e.after, lib, r);
    t.rec.before = currentParamValue(*e.before, r, lib);
    t.rec.tolerance = recordTolerance(*e.after, r);
    // A tuning parameter's new lane: on the selected track, else the master (any track may hold it).
    const doc::Track* home = selectedTrack_.valid() ? doc::findTrackPtr(*e.after, selectedTrack_) : nullptr;
    if (home == nullptr) home = e.after->master.get();
    if (home != nullptr) t.rec.home = home->id;
    autoTakes_.push_back(std::move(t));
    it = autoTakes_.end() - 1;
  }
  const bool held = store_.inGesture();
  if (!it->open) {
    doc::ops::RecordedTouch touch;
    touch.latch = !held;
    it->rec.touches.push_back(std::move(touch));
    it->open = held;
    // The hand's value plays while touched: the lane is overridden (a gesture's touch until its release, a latch until
    // the session ends).
    const auto o = std::lower_bound(overrides_.begin(), overrides_.end(), r);
    if ((o == overrides_.end() || !(*o == r)) && automated(*e.after, r)) {
      overrides_.insert(o, r);
      it->overrode = held;
    }
  }
  doc::ops::RecordedTouch& touch = it->rec.touches.back();
  const auto v = static_cast<float>(currentParamValue(*e.after, r, lib));
  touch.samples.push_back(doc::Breakpoint{tick, v, 0.0f, {}});
  touch.end = std::max(touch.end, tick);
  return true;
}

// A gesture ended: its touches are released (`cancel`, Esc: dropped) and the lanes they overrode play again. True when
// an override was lifted.
bool ViewContext::releaseTouches(bool cancel) {
  bool lifted = false;
  std::optional<Ticks> now;
  bool asked = false;
  for (AutoTake& t : autoTakes_) {
    if (!t.open) continue;
    t.open = false;
    if (cancel) {
      t.rec.touches.pop_back();
    } else {
      if (!asked) {
        now = recordTick(*store_.current());
        asked = true;
      }
      doc::ops::RecordedTouch& touch = t.rec.touches.back();
      if (now) touch.end = std::max(touch.end, *now);
    }
    if (t.overrode) {
      t.overrode = false;
      if (const auto o = std::lower_bound(overrides_.begin(), overrides_.end(), t.rec.param);
          o != overrides_.end() && *o == t.rec.param) {
        overrides_.erase(o);
        lifted = true;
      }
    }
  }
  std::erase_if(autoTakes_, [](const AutoTake& t) { return t.rec.touches.empty(); });
  return lifted;
}

std::vector<doc::ops::RecordedAutomation> ViewContext::takeRecordedAutomation(std::optional<Ticks> end) {
  std::vector<doc::ops::RecordedAutomation> out;
  bool lifted = false;
  for (AutoTake& t : autoTakes_) {
    if (t.open && end && !t.rec.touches.empty()) t.rec.touches.back().end = std::max(t.rec.touches.back().end, *end);
    if (const auto o = std::lower_bound(overrides_.begin(), overrides_.end(), t.rec.param);
        o != overrides_.end() && *o == t.rec.param) {
      overrides_.erase(o);
      lifted = true;
    }
    out.push_back(std::move(t.rec));
  }
  autoTakes_.clear();
  if (lifted) notify(view_change::kAutomation);
  return out;
}

bool ViewContext::automationOverridden(const doc::ParamRef& p) const noexcept {
  return std::binary_search(overrides_.begin(), overrides_.end(), p);
}

void ViewContext::overrideAutomation(const doc::ParamRef& p) {
  const auto it = std::lower_bound(overrides_.begin(), overrides_.end(), p);
  if (it != overrides_.end() && *it == p) return;
  overrides_.insert(it, p);
  notify(view_change::kAutomation);
}

void ViewContext::reenableAutomation() {
  if (overrides_.empty()) return;
  overrides_.clear();
  notify(view_change::kAutomation);
}

bool ViewContext::reenableAutomation(std::span<const doc::ParamRef> only) {
  if (std::erase_if(overrides_, [&](const doc::ParamRef& r) { return std::find(only.begin(), only.end(), r) != only.end(); }) == 0) return false;
  notify(view_change::kAutomation);
  return true;
}

void ViewContext::showAutomation(doc::TrackId track, const doc::ParamRef& p, bool reveal) {
  showAutomation_ = ShowAutomationRequest{track, p, reveal};
  notify(view_change::kShowAutomation);
}

void ViewContext::pluginParamTouched(doc::DeviceId device, uint32_t param) {  // PB.7
  const doc::Snapshot& s = doc();
  const doc::DeviceLoc loc = s != nullptr ? doc::findDevice(*s, device) : doc::DeviceLoc{};
  if (loc.track == nullptr || loc.device->plugin == nullptr || loc.device->plugin->param(param) == nullptr) return;
  std::string name = doc::pluginParamName(param);
  const doc::TrackId track = loc.track->id;
  const std::vector<uint32_t>& conf = loc.device->configured;
  const bool add = pluginConfiguring(device) && std::find(conf.begin(), conf.end(), param) == conf.end();
  lastTouched_ = TouchedParam{device, name};
  showAutomation(track, doc::ParamRef::device(device, std::move(name)), false);
  if (add) (void)store().dispatch(doc::SetPluginParamConfigured{device, param, true});
}

bool ViewContext::pluginConfiguring(doc::DeviceId device) const noexcept {
  return std::find(configuring_.begin(), configuring_.end(), device) != configuring_.end();
}

void ViewContext::setPluginConfiguring(doc::DeviceId device, bool on) {
  if (pluginConfiguring(device) == on) return;
  if (on) configuring_.push_back(device);
  else std::erase(configuring_, device);
}

std::optional<ViewContext::ShowAutomationRequest> ViewContext::takeShowAutomation() noexcept {
  std::optional<ShowAutomationRequest> r = showAutomation_;
  showAutomation_.reset();
  return r;
}

void ViewContext::setViewPrefs(const ViewPrefs& p) {
  if (p == viewPrefs_) return;
  const bool preset = p.macroPreset != viewPrefs_.macroPreset;
  const bool theme = p.theme != viewPrefs_.theme || p.themeParts != viewPrefs_.themeParts;
  const bool grid = p.grid != viewPrefs_.grid;
  viewPrefs_ = p;
  if (grid) {  // GZ.1: loaded, or set in another project's tab (setGrid's own is in place already)
    GridSpec g = p.grid;
    g.snap = grid_.snap;
    g.off = grid_.off;
    if (g != grid_) {
      grid_ = g;
      notify(view_change::kGrid);
    }
  }
  if (preset) (void)macro_->usePreset(viewPrefs_.macroPreset);  // T8.1
  if (theme && themeApplier_) themeApplier_(viewPrefs_.theme, viewPrefs_.themeParts);  // TH.1, BR20.E
  if (viewPrefsListener_) viewPrefsListener_(viewPrefs_);
  notify(view_change::kPrefs);  // OP.2
}

// --- actions --------------------------------------------------------------------------------------------

void ViewContext::declareViewActions(std::span<const std::string_view> ids) {
  viewActions_.reserve(viewActions_.size() + ids.size());
  for (std::string_view id : ids) {
    const size_t i = viewActions_.size();
    viewActions_.push_back({std::string(id), {}, {}});
    // Steps repeat while the key is held (Live nudges notes on auto-repeat): the arrow-key steps up / down, left /
    // right, previous / next, and the note lengths (bug-ji-input: Shift+Left / Right held kept extending only once).
    ui::ActionOptions opt;
    opt.repeatable = id.ends_with("Up") || id.ends_with("Down") || id.ends_with("Left") || id.ends_with("Right") ||
                     id.ends_with("Prev") || id.ends_with("Next") || id == "pianoroll.shorten" || id == "pianoroll.lengthen" ||
                     id.ends_with(".duplicate");  // BR22.A: held, Ctrl+D goes on duplicating
    [[maybe_unused]] auto r = actions_.add(
        std::string(id),
        [this, i] {
          if (viewActions_[i].handler) viewActions_[i].handler();
        },
        [this, i] { return viewActions_[i].handler && (!viewActions_[i].enabled || viewActions_[i].enabled()); }, opt);
    assert(r.ok());
  }
}

void ViewContext::setViewAction(std::string_view id, std::function<void()> handler, std::function<bool()> enabled) {
  for (ViewAction& a : viewActions_)
    if (a.id == id) {
      a.handler = std::move(handler);
      a.enabled = std::move(enabled);
      return;
    }
  assert(false && "setViewAction: unknown view action id");
}

void ViewContext::clearViewAction(std::string_view id) {
  for (ViewAction& a : viewActions_)
    if (a.id == id) {
      a.handler = nullptr;
      a.enabled = nullptr;
    }
}

ui::ScopeId ViewContext::scope(std::string_view name) {
  if (std::find(scopes_.begin(), scopes_.end(), name) == scopes_.end()) scopes_.emplace_back(name);
  return keymap_.scope(name);
}

Status ViewContext::applyKeymap(const ui::KeymapFile& all) {
  // SV.1: the keys that only open a shelved view stay free.
  ui::KeymapFile file = all;
  std::erase_if(file.entries, [this](const ui::KeymapEntry& e) { return opensShelvedView(shelved_, e.action); });
  // Fresh bindings, same scope ids: re-intern the scopes in their original order.
  ui::Keymap fresh;
  for (const std::string& s : scopes_) (void)fresh.scope(s);
  if (Status st = ui::applyKeymapFile(file, actions_, fresh); !st) return st;
  for (const ui::KeymapEntry& e : file.entries)
    if (std::find(scopes_.begin(), scopes_.end(), e.scope) == scopes_.end()) scopes_.push_back(e.scope);
  keymap_ = std::move(fresh);
  return Ok{};
}

Status ViewContext::applyDefaultKeymap() {
  auto file = ui::loadKeymapFile(ui::defaultKeymapPath());
  if (!file) return std::move(file).error();
  return applyKeymap(*file);
}

void ViewContext::registerGlobalActions() {
  auto add = [this](std::string id, ui::ActionRegistry::Handler h, ui::ActionRegistry::Enabled en = {}, ui::ActionOptions opt = {}) {
    [[maybe_unused]] auto r = actions_.add(std::move(id), std::move(h), std::move(en), opt);
    assert(r.ok());
  };
  add("transport.playStop", [this] { togglePlay(); });
  add("transport.continue", [this] { continuePlayback(); });
  add("view.toggleFollow", [this] { setFollow(!follow_); });  // bug-roll-playhead: every timeline view follows
  add("transport.record", [this] { record(); });  // T6.6 / T6.7: Record (F9)
  add("transport.captureMidi", [this] { captureMidi(); });  // T6.9: Capture MIDI (Ctrl+Shift+C)
  add("transport.panic", [this] {  // M6 review L16: all notes off, bends reset (Ctrl+Shift+Space)
    transport_.panic();
    setStatus("Panic: all notes off");
  });
  // T6.4: the computer MIDI keyboard (Live's M).
  add("keyboard.toggleComputerMidi", [this] { computerKeyboard_.setActive(!computerKeyboard_.active()); });
  computerKeyboard_.layoutSource = [this] { return keyboardLayout(); };  // KB.1
  computerKeyboard_.onNotes = [this](const ComputerKeyboard&) { notify(view_change::kLiveNotes); };  // TU.2
  // T8.1: macro mode (Ctrl+CapsLock; the control bar's MACRO lamp).
  add("macro.toggle", [this] { macro_->toggle(); });
  computerKeyboard_.onChanged = [this](const ComputerKeyboard& k) {
    if (k.active()) macro_->setOn(false);  // T8.1: one key listener at a time
    notify(view_change::kKeyboard);  // KB.1: the control bar's button
    if (!k.active()) {
      setStatus("Computer MIDI Keyboard off");
      return;
    }
    const ComputerKeyboard::Layout l = keyboardLayout();
    setStatus("Computer MIDI Keyboard on: " + ComputerKeyboard::layoutName(l, k.scaleMode()) + ", equave " +
              std::string(k.equave() > 0 ? "+" : "") + std::to_string(k.equave()) + ", velocity " +
              std::to_string(k.velocity()) +
              (l.piano ? " (Z / X equave, C / V velocity)" : " (Page Up / Down equave, Home / End velocity)"));
  };
  // Disabled while there is nothing to undo or a gesture is running: the chord then falls through (Q27). A wheel run's
  // gesture is committed by the key press before this runs (SW-A-03: UiTree::finishWheelRun), and a focused text
  // field keeps Ctrl+Z (SW-A-02).
  // Held, both go on step by step, as Ctrl+D does (BR22.A).
  add("edit.undo", [this] { (void)undo(); }, [this] { return canUndo(); }, {.repeatable = true});
  // VS.5: a command works on what the user sees: late edits are in the document before it reads it (the store alone would bring
  // them in between what the command worked out and its edit). Not what only starts and stops the playback: it reads no document, and
  // to be hurried costs a stroke of the EQ brush its likeness (VS.16: a coarser fit), above all right after painting, to hear it.
  actions_.before = [this, none = std::array{actions_.find("edit.undo"), actions_.find("transport.playStop"), actions_.find("transport.continue"),
                                             actions_.find("transport.panic")}](ui::ActionIndex a) {
    if (std::find(none.begin(), none.end(), a) == none.end()) (void)settledDoc();
  };
  add("edit.redo", [this] { (void)redo(); }, [this] { return canRedo(); }, {.repeatable = true});
  add("file.new", [this] { requestNew(); });
  add("file.open", [this] { requestOpen(); }, [this] { return dialogs_ != nullptr; });
  add("file.save", [this] { requestSave(); }, [this] { return dialogs_ != nullptr || !projectDir_.empty(); });
  add("file.saveAs", [this] { requestSaveAs(); }, [this] { return dialogs_ != nullptr; });
  // TB.5: the project tabs (disabled without them: the chords fall through).
  add("file.closeTab", [this] { tabs_->closeTab(0); }, [this] { return tabs_ != nullptr; });
  add("file.nextTab", [this] { tabs_->stepTab(1); }, [this] { return tabs_ != nullptr && tabs_->tabCount() > 1; });
  add("file.previousTab", [this] { tabs_->stepTab(-1); }, [this] { return tabs_ != nullptr && tabs_->tabCount() > 1; });
  add("view.toggleClipDevice", [this] { toggleClipDevice(); }, [this] { return !shelved_.deviceView; });
  add("view.toggleClipWindow", [this] { toggleClipWindow(); }, [this] { return clipWindowFloats(); });  // ZW.6
  add("view.toggleDetail", [this] { setDetailVisible(!detailVisible_); });
  add("edit.toggleDrawMode", [this] { setDrawMode(!drawMode_); });
  // Ctrl+1–5 edit the one grid both editors share (T3.3 GridSpec commands; Q33).
  add("grid.narrow", [this] { setGrid(grid_.narrowed()); });
  add("grid.widen", [this] { setGrid(grid_.widened()); });
  add("grid.toggleTriplet", [this] { setGrid(grid_.tripletToggled()); });
  add("grid.toggleSnap", [this] { setGrid(grid_.snapToggled()); });
  add("grid.toggleFixed", [this] { setGrid(grid_.modeToggled()); });
  add("view.toggleTunings", [this] { setTuningsVisible(!tuningsVisible_); });
  add("view.toggleBrowser", [this] { setBrowserVisible(!browserVisible_); });  // T5.10
  // T5.8: File > Collect All and Save (an untitled project is saved first) and Relink Missing Samples.
  add("file.collectAllAndSave",
      [this] {
        if (projectDir_.empty()) requestSaveAs([this] { (void)collectAllAndSave(); });
        else (void)collectAllAndSave();
      },
      [this] { return !collecting() && (dialogs_ != nullptr || !projectDir_.empty()); });
  add("mapping.toggleMidiMap", [this] { setMidiMapMode(!midiMapMode_); });  // VP.9
  // MM.2: Esc cancels a pending MIDI Learn, else ends MIDI Map mode (as Live's); with neither it is not this (falls through).
  add("mapping.cancel", [this] { (void)cancelMidiMapping(); }, [this] { return learnOnce_ || midiMapMode_; });
  add("file.importAls", [this] { requestImportAls(); }, [this] { return dialogs_ != nullptr; });  // AL.1
  add("file.exportScala", [this] { exportScalaTuning(*this, TuningTarget::forProject()); },
      [this] { return dialogs_ != nullptr; });  // VP.8
  add("file.relinkSamples",
      [this] {
        if (dialogs_) dialogs_->chooseFolder([this](std::string folder) { (void)relinkMissingSamples(folder); });
      },
      [this] { return dialogs_ != nullptr && !missing_.empty(); });
}

}  // namespace pq::views

// ---- FD.12: the lane owner of a control (view_context.h "SPREAD TOOL") ---------------------------------------------

namespace pq::views {

struct ViewContext::LaneOwners {
  doc::Snapshot of;
  doc::LaneWidths widths;
};

const ViewContext::LaneOwners& ViewContext::laneOwners(const doc::Snapshot& s) const {
  if (owners_ == nullptr || owners_->of != s) {
    // SS.8b: the cable plan worked them out already, when it is of this very document (it comes first in a circuit's rebuild).
    const doc::CablePlan* plan = cablePlans_ != nullptr ? cablePlans_->last() : nullptr;
    const doc::LaneWidths* planned = plan != nullptr ? plan->laneWidths(*s) : nullptr;
    owners_ = std::make_shared<LaneOwners>(LaneOwners{s, planned != nullptr ? *planned : doc::laneWidths(*s)});
  }
  return *owners_;
}

const doc::VoiceContexts* ViewContext::plannedVoiceContexts() const noexcept {
  const doc::CablePlan* plan = cablePlans_ != nullptr && doc() != nullptr ? cablePlans_->last() : nullptr;
  return plan != nullptr ? plan->voiceContexts(*doc()) : nullptr;
}

ViewContext::LaneOwner ViewContext::laneOwner(doc::DeviceId block) const {
  const doc::Snapshot s = doc();
  if (s == nullptr) return {};
  const doc::DeviceLoc l = doc::findDevice(*s, block);
  if (l.device == nullptr) return {};
  const doc::LaneTabsOwner o = doc::laneTabsOwner(laneOwners(s).widths, l.list(), *l.device);
  if (o.lanes == 0) return {};
  const doc::Device* m = doc::findDevice(*s, o.module).device;
  return {o.module, o.lanes, m != nullptr ? doc::laneMaskOn(doc::laneMaskOff(*m), o.lanes) : 0u};
}

doc::LaneShape ViewContext::laneShapeOn(doc::DeviceId module) const {
  const doc::Snapshot s = doc();
  if (s == nullptr) return {};
  return laneOwners(s).widths.onShape(module);
}

std::shared_ptr<const doc::CablePlan> ViewContext::cablePlan() {
  if (doc() == nullptr || devices_ == nullptr) return nullptr;
  if (cablePlans_ == nullptr) cablePlans_ = std::make_shared<doc::CablePlans>();
  return cablePlans_->of(*doc(), *devices_);
}

std::shared_ptr<const doc::CablePlan> ViewContext::setNext(const doc::Snapshot& next, const doc::DeviceLibrary* devices, std::shared_ptr<const doc::CablePlan> plan, std::shared_ptr<const doc::LoweredProject> lowered) {
  if (devices == nullptr || devices != devices_) return nullptr;
  std::shared_ptr<const doc::CablePlan> before;
  if (plan != nullptr) {
    if (cablePlans_ == nullptr) cablePlans_ = std::make_shared<doc::CablePlans>();
    before = cablePlans_->take(std::move(plan), *devices);
  }
  if (lowered != nullptr) viewLowering_ = std::move(lowered), viewLoweringOf_ = next;  // (viewLoweringAt_: when a circuit takes it)
  return before;
}

Result<std::shared_ptr<const doc::LoweredProject>> ViewContext::viewLowering(const doc::LoweredProject* before) {
  if (viewLowering_ != nullptr && viewLoweringOf_ == doc() && doc::playsTheseRenders(*viewLowering_, frozenSlotOf())) {
    viewLoweringAt_ = structural_;
    return viewLowering_;
  }
  Result<doc::LoweredProject> low = doc::lower(*doc(), doc::viewLowerOptions(devices_), viewLowering_ != nullptr ? viewLowering_.get() : before, cablePlan().get());
  if (!low) return std::move(low).error();
  setViewLowering(std::make_shared<const doc::LoweredProject>(std::move(low).value()));
  return viewLowering_;
}

void ViewContext::setViewLowering(std::shared_ptr<const doc::LoweredProject> lowered) {
  viewLowering_ = std::move(lowered);
  viewLoweringOf_ = doc();
  viewLoweringAt_ = structural_;
}

struct ViewContext::KeptEqs {
  struct Of {
    doc::Snapshot document;
    std::vector<std::pair<doc::TrackId, std::shared_ptr<const doc::TrackEqs>>> tracks;
  };
  Of now, before;
};

std::shared_ptr<const doc::TrackEqs> ViewContext::trackEqs(const doc::Project& p, doc::TrackId track) const {
  if (eqs_ == nullptr) eqs_ = std::make_shared<KeptEqs>();
  KeptEqs& k = *eqs_;
  if (k.now.document != doc()) {
    std::swap(k.now, k.before);  // (an undo goes back to that one)
    if (k.now.document != doc()) k.now = {doc(), {}};
  }
  KeptEqs::Of* const of = &p == k.now.document.get() ? &k.now : &p == k.before.document.get() ? &k.before : nullptr;
  if (of != nullptr)
    for (const auto& [id, eqs] : of->tracks)
      if (id == track) return eqs;
  auto eqs = std::make_shared<const doc::TrackEqs>(doc::trackEqs(p, track));
  if (of != nullptr) of->tracks.emplace_back(track, eqs);
  return eqs;
}

const std::vector<doc::PaintEq>& ViewContext::paintEqs(doc::TrackId track) const { return trackEqs(*doc(), track)->eqs; }  // (kept: eqs_)

const doc::PaintEq* ViewContext::paintEq(const doc::PaintTarget& t) const { return t.track.valid() ? doc::paintEqIn(paintEqs(t.track), t) : nullptr; }

std::optional<doc::PaintHome> ViewContext::paintHome(const doc::PaintTarget& t) const {
  return t.track.valid() ? trackEqs(*doc(), t.track)->home(t) : std::nullopt;
}

const doc::LaneWidths& ViewContext::laneWidths() const {
  static const doc::LaneWidths kNone;
  const doc::Snapshot s = doc();
  if (s == nullptr) return kNone;
  return laneOwners(s).widths;
}

}  // namespace pq::views
