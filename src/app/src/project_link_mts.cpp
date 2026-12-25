// VP.11: MTS-ESP, the link's side (pq/app/project_link.h "MTS-ESP"; ARCHITECTURE "Plugin hosting" → MTS-ESP).
#include <cmath>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#include "pq/app/mts_esp.h"
#include "pq/app/project_link.h"
#include "pq/document/input_map.h"
#include "pq/document/pitch_resolve.h"
#include "pq/document/plugin_devices.h"
#include "pq/plugins/hosted_plugin.h"

namespace pq::app {

namespace {

bool sameDesc(const engine::MtsTableDesc& a, const engine::MtsTableDesc& b) noexcept {
  if (a.table != b.table || a.view != b.view || a.generator != b.generator || a.period != b.period ||
      a.stretch != b.stretch || a.reference != b.reference)
    return false;
  for (uint32_t k = 0; k < engine::kMtsKeys; ++k)
    if (a.keys[k].hz != b.keys[k].hz || a.keys[k].degree != b.keys[k].degree || a.keys[k].follow != b.keys[k].follow)
      return false;
  return true;
}

// Equal tables but for their index (two tracks that play the same key map share one).
bool sameTable(engine::MtsTableDesc a, const engine::MtsTableDesc& b) noexcept {
  a.table = b.table;
  return sameDesc(a, b);
}

}  // namespace

void ProjectLink::setMtsMaster(MtsEspMaster* master) {  // UI thread
  mtsMaster_ = master;
  mtsMasterChanged();
}

void ProjectLink::mtsMasterChanged() {  // UI thread
  if (current_) publishMtsTables(*current_, false);
  if (ctx_ != nullptr) ctx_->responsesArrived();  // IS.8d: what the views say of the plugins that follow it (mtsProblem)
}

uint8_t ProjectLink::mtsChannelOf(doc::DeviceId d) const {
  const auto it = mtsDevices_.find(d.value);
  return it != mtsDevices_.end() ? it->second.first : uint8_t{0};
}

std::string ProjectLink::mtsProblem(doc::DeviceId d, bool* wrong) {  // UI thread
  const auto it = mtsDevices_.find(d.value);
  if (it == mtsDevices_.end()) return {};
  std::string m;
  auto add = [&](std::string s, bool sure = true) {
    m += (m.empty() ? "" : " \xC2\xB7 ") + std::move(s);
    if (sure && wrong != nullptr) *wrong = true;
  };
  if (mtsMaster_ == nullptr || !mtsMaster_->registered())
    add("MTS-ESP master is off (Preferences \xE2\x86\x92 MIDI): the plugin keeps its own tuning");
  if (it->second.second) add("more than 15 MTS-ESP tunings: plays the default table");
  else if (it->second.first != 0) add("this plugin may follow the default tuning (if it ignores MIDI channel tables)", false);
  if (plugins_)
    if (plugins::HostedPlugin* h = plugins_->find(d); h != nullptr && h->offTableNotes() > 0)
      add(std::to_string(h->offTableNotes()) + " notes off the MTS-ESP table played at its pitch");
  return m;
}

const ProjectLink::MtsCacheEntry* ProjectLink::mtsEntry(const doc::Project& p, const doc::Track* t,
                                                        const doc::Snapshot& snap) {  // UI thread
  doc::EffectiveTuning eff;
  if (t != nullptr) {
    const std::optional<doc::TrackPath> path = doc::findTrack(p, t->id);
    if (!path) return nullptr;
    eff = doc::effectiveTuningRef(p, *path);
  } else if (const doc::TuningSlot* d = doc::defaultTuningOf(p)) {
    eff = doc::EffectiveTuning{&d->def, d->id};
  }
  if (eff.def == nullptr) return nullptr;
  EntryPtr table;
  if (eff.main.valid() && doc::hasTuningSignal(*eff.def)) {
    std::lock_guard lock(mutex_);
    if (const EntryPtr* e = tuningEntry(eff.main, *eff.def); e != nullptr && (*e)->built) table = *e;
  }
  const doc::NoteInput input = t != nullptr ? t->noteInput : doc::NoteInput{};
  const uint32_t key = t != nullptr ? t->id.value : 0u;
  auto it = mtsCache_.find(key);
  if (it != mtsCache_.end() && it->second.def == eff.def && it->second.table == table.get() && it->second.input == input)
    return &it->second;
  std::shared_ptr<const tuning::Tuning> play;
  if (table) play = std::shared_ptr<const tuning::Tuning>(table, &*table->built);
  auto map = t != nullptr ? doc::buildInputPitchMap(p, t->id, input, play)
                          : doc::buildTuningInputMap(p, eff.main, input, play);
  if (!map.ok()) return nullptr;
  const doc::InputPitchMap& im = **map;
  MtsCacheEntry e;
  e.def = eff.def;
  e.table = table.get();
  e.input = input;
  e.from = snap;
  e.held = table;
  e.tuning = eff.main;
  e.edo = eff.def->edo() != nullptr;
  if (const doc::TuningSlot* s = doc::findTuning(p, eff.main)) e.name = s->name;
  const dsp::TuningTableView* view = table ? &table->table.view() : nullptr;
  e.desc.view = view;
  const int64_t n = view != nullptr ? int64_t{view->n} * view->periodsPerEquave : 0;
  for (uint32_t k = 0; k < engine::kMtsKeys; ++k) {
    const doc::InputPitch& ip = im.at(static_cast<uint8_t>(k));
    engine::MtsKey& mk = e.desc.keys[k];
    if (!ip.mapped || !(ip.hz > 0.0) || !std::isfinite(ip.hz)) continue;
    mk.hz = ip.hz;
    if (view == nullptr || ip.follow == doc::PitchFollow::Static || ip.signal != eff.main) continue;
    if (ip.follow == doc::PitchFollow::Degree) {
      mk.follow = engine::MtsFollow::Degree;
      mk.degree = int64_t{ip.equave} * n + ip.degree;
    } else {
      mk.follow = engine::MtsFollow::Reference;
    }
  }
  auto [slot, inserted] = mtsCache_.insert_or_assign(key, std::move(e));
  (void)inserted;
  return &slot->second;
}

void ProjectLink::publishMtsTables(const doc::Project& p, bool force) {  // UI thread
  if (!engine_) return;
  // Who needs tables: the registered master, and every instrument plugin in MtsEsp mode (its key choice).
  struct Want {
    uint32_t device;
    const doc::Track* track;
  };
  std::vector<Want> plugins;
  doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track& t) {
    if (doc::isPluginDevice(d) && d.kind == doc::DeviceKind::Instrument && t.kind == doc::TrackKind::Midi &&
        doc::pluginPitchOut(d) == doc::PluginPitchOut::MtsEsp)
      plugins.push_back({d.id.value, &t});
  });
  const bool master = mtsMaster_ != nullptr && mtsMaster_->registered();
  std::map<uint32_t, std::pair<uint8_t, bool>> devices;
  std::vector<engine::MtsTableDesc> tables;
  std::vector<std::shared_ptr<const void>> keep;
  std::string name;
  if (master || !plugins.empty()) {
    const doc::Track* source = doc::findTrackPtr(p, p.mtsEspSource);
    if (source != nullptr && (source->kind != doc::TrackKind::Midi || !source->active)) source = nullptr;
    auto withParams = [&](const MtsCacheEntry& e, uint32_t index) {
      engine::MtsTableDesc d = e.desc;
      d.table = index;
      if (d.view != nullptr && e.tuning.valid()) {
        const std::string k = "tuning:" + std::to_string(e.tuning.value);
        d.reference = paramSlot(k + ":reference");
        d.period = paramSlot(k + (e.edo ? ":equave" : ":period"));
        if (!e.edo) {
          d.generator = paramSlot(k + ":generator");
          d.stretch = paramSlot(k + ":stretch");
        }
      }
      if (e.held) keep.push_back(e.held);
      return d;
    };
    if (const MtsCacheEntry* src = mtsEntry(p, source, current_)) {
      tables.push_back(withParams(*src, 0));
      name = src->name;
    }
    for (const Want& w : plugins) {
      uint8_t channel = 0;
      bool full = false;
      if (const MtsCacheEntry* e = w.track == source ? nullptr : mtsEntry(p, w.track, current_)) {
        const engine::MtsTableDesc d = withParams(*e, 0);
        int32_t found = -1;
        for (size_t i = 0; i < tables.size() && found < 0; ++i)
          if (sameTable(d, tables[i])) found = static_cast<int32_t>(tables[i].table);
        if (found >= 0) {
          channel = static_cast<uint8_t>(found);
        } else if (tables.size() < engine::kMtsTables && !tables.empty()) {
          channel = static_cast<uint8_t>(tables.size());
          tables.push_back(d);
          tables.back().table = channel;
        } else {
          full = !tables.empty();
        }
      }
      devices[w.device] = {channel, full};
    }
  }
  // Cached maps of tracks that are gone go too (they hold old snapshots).
  std::erase_if(mtsCache_, [&](const auto& kv) { return kv.first != 0 && doc::findTrackPtr(p, doc::TrackId{kv.first}) == nullptr; });
  mtsDevices_ = std::move(devices);
  std::map<uint32_t, uint8_t> channels;
  for (const auto& [d, c] : mtsDevices_) channels[d] = c.first;
  if (plugins_) plugins_->setMts(mtsOut_.get(), std::move(channels));
  if (mtsMaster_ != nullptr && master) mtsMaster_->setScaleName(name);
  bool same = !force && mtsHasImage_ == !tables.empty() && tables.size() == mtsPublished_.size();
  for (size_t i = 0; same && i < tables.size(); ++i) same = sameDesc(tables[i], mtsPublished_[i]);
  if (same) return;
  mtsPublished_ = tables;
  mtsTableCount_ = static_cast<uint32_t>(tables.size());
  mtsHasImage_ = !tables.empty();
  ++mtsPublishes_;
  if (tables.empty()) {
    engine_->mtsTables().publish(nullptr);
  } else {
    auto img = std::make_unique<engine::MtsTableImage>();
    img->tables = std::move(tables);
    img->keepAlive = std::move(keep);
    engine_->mtsTables().publish(std::move(img));
  }
  engine_->mtsTables().collect(engine_->audioStopped());
  engine_->wake();
}

}  // namespace pq::app
