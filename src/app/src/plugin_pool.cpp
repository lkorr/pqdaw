// VP.4: the playback link's plugin instances (pq/app/plugin_pool.h).
#include "pq/app/plugin_pool.h"

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

#include "pq/document/plugin_devices.h"
#include "pq/plugins/hosted_plugin.h"

namespace pq::app {

namespace fs = std::filesystem;

namespace {

double nowSeconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

fs::path u8Path(const std::string& s) {
  return fs::path(std::u8string(reinterpret_cast<const char8_t*>(s.data()), s.size()));
}

std::string identity(const doc::PluginRef& r) { return r.format + ":" + r.uid; }

}  // namespace

doc::PluginRef pluginRefOf(const plugins::PluginDescriptor& d) {
  doc::PluginRef r;
  r.format = std::string(plugins::formatName(d.format));
  r.uid = d.uid;
  r.name = d.name;
  r.vendor = d.vendor;
  r.version = d.version;
  r.path = d.path;
  r.mainIn = d.mainIn;
  r.mainOut = d.mainOut;
  r.sidechainIn = d.sidechainIn;
  r.noteIn = d.noteIn;
  r.latency = d.latency;
  r.tail = d.tail;
  for (const plugins::ParamInfo& p : d.params) {
    doc::PluginParamRef q;
    q.id = p.id;
    q.name = p.name;
    q.defaultValue = p.defaultValue;
    q.steps = p.steps;
    q.flags = p.flags;
    r.params.push_back(std::move(q));
  }
  return r;
}

plugins::PluginDescriptor descriptorOf(const doc::PluginRef& r) {
  plugins::PluginDescriptor d;
  d.format = r.format == "clap" ? plugins::PluginFormat::Clap : plugins::PluginFormat::Vst3;
  d.uid = r.uid;
  d.name = r.name;
  d.vendor = r.vendor;
  d.version = r.version;
  d.path = r.path;
  d.category = r.noteIn > 0 && r.mainIn == 0 ? plugins::PluginCategory::Instrument : plugins::PluginCategory::Effect;
  d.mainIn = r.mainIn;
  d.mainOut = r.mainOut;
  d.sidechainIn = r.sidechainIn;
  d.noteIn = r.noteIn;
  d.latency = r.latency;
  d.tail = r.tail;
  for (const doc::PluginParamRef& p : r.params) {
    plugins::ParamInfo q;
    q.id = p.id;
    q.name = p.name;
    q.defaultValue = p.defaultValue;
    q.steps = p.steps;
    q.flags = p.flags;
    d.params.push_back(std::move(q));
  }
  return d;
}

std::string stateKey(std::span<const uint8_t> blob) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (uint8_t b : blob) {
    h ^= b;
    h *= 0x100000001b3ull;
  }
  char hex[17];
  std::snprintf(hex, sizeof hex, "%016llx", static_cast<unsigned long long>(h));
  return hex;
}

PluginPool::PluginPool(const Config& c) : cfg_(c), slots_(new engine::PluginSlot*[kMaxPluginSlots]()) {}

PluginPool::~PluginPool() {
  for (auto& [id, e] : live_)
    if (e.plugin) e.plugin->shutdown();
}

void PluginPool::setWaker(plugins::HostRequests::Waker w, void* user) noexcept {
  waker_ = w;
  wakerUser_ = user;
  for (auto& [id, e] : live_)
    if (e.plugin && e.plugin->instance()) e.plugin->instance()->requests().setWaker(w, user);
}

uint32_t PluginPool::takeSlot() {
  const double now = nowSeconds();
  for (size_t i = 0; i < freed_.size(); ++i)
    if (now - freed_[i].second >= kSlotReuseSeconds) {
      const uint32_t s = freed_[i].first;
      freed_.erase(freed_.begin() + static_cast<std::ptrdiff_t>(i));
      return s;
    }
  return nextSlot_ < kMaxPluginSlots ? nextSlot_++ : doc::kNoPluginSlot;
}

std::unique_ptr<plugins::HostedPlugin> PluginPool::make(const doc::Device& d) {
  const plugins::PluginDescriptor desc = descriptorOf(*d.plugin);
  auto h = plugins::HostedPlugin::create(desc, cfg_.sampleRate, cfg_.maxBlockFrames, cfg_.offline);
  if (!h) {
    std::fprintf(stderr, "pqdaw: plugin '%s' (%s) is missing: %s\n", desc.name.c_str(), desc.path.c_str(),
                 h.error().message.c_str());
    return plugins::HostedPlugin::missing(desc, cfg_.maxBlockFrames);
  }
  std::unique_ptr<plugins::HostedPlugin> p = std::move(*h);
  plugins::PluginInstance& inst = *p->instance();
  inst.requests().setWaker(waker_, wakerUser_);
  // The state: a removed instance's (an undo), else the project's saved one.
  std::vector<uint8_t> blob;
  if (auto it = stateCache_.find(d.id.value); it != stateCache_.end()) {
    blob = std::move(it->second);
    stateCache_.erase(it);
  } else if (!d.plugin->state.empty() && !projectDir_.empty()) {
    std::ifstream f(u8Path(projectDir_) / "plugins" / (d.plugin->state + ".bin"), std::ios::binary);
    if (f) blob.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    else std::fprintf(stderr, "pqdaw: plugin '%s': its saved state %s.bin is missing\n", desc.name.c_str(), d.plugin->state.c_str());
  }
  if (!blob.empty()) {
    if (Status s = inst.loadState(blob); !s.ok())
      std::fprintf(stderr, "pqdaw: plugin '%s': its state did not load: %s\n", desc.name.c_str(), s.error().message.c_str());
  }
  // The document's values (its exposed params) win over the state's.
  for (const doc::DeviceValue& v : d.params)
    if (const auto id = doc::pluginParamId(v.name)) inst.setParam(*id, v.value);
  p->refreshLatencyAndTail();
  (void)inst.pumpMainThread();  // what loading raised (a latency change) is what refresh just read
  return p;
}

void PluginPool::retire(uint32_t device, Entry& e) {
  if (e.plugin) {
    if (plugins::PluginInstance* inst = e.plugin->instance())
      if (auto st = inst->saveState(); st.ok() && !st->empty()) stateCache_[device] = std::move(*st);
    e.plugin->shutdown();
    graveyard_.push_back(std::move(e.plugin));
  }
  if (e.slot != doc::kNoPluginSlot) freed_.emplace_back(e.slot, nowSeconds());
}

bool PluginPool::sync(const doc::Project& p) {
  bool changed = false;
  std::map<uint32_t, const doc::Device*> want;
  doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track&) {
    if (doc::isPluginDevice(d) && d.plugin) want.emplace(d.id.value, &d);
  });
  for (auto it = live_.begin(); it != live_.end();) {
    const auto w = want.find(it->first);
    if (w == want.end() || identity(*w->second->plugin) != it->second.key) {
      retire(it->first, it->second);
      it = live_.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }
  for (const auto& [id, d] : want) {
    if (live_.count(id) != 0) continue;
    Entry e;
    e.slot = takeSlot();
    e.key = identity(*d->plugin);
    e.plugin = make(*d);
    if (e.slot != doc::kNoPluginSlot) slots_[e.slot] = &e.plugin->slot();
    live_.emplace(id, std::move(e));
    changed = true;
  }
  std::lock_guard lock(mu_);
  std::map<uint32_t, std::pair<uint32_t, uint32_t>> next;
  for (const auto& [id, e] : live_) next[id] = {e.slot, e.plugin->latency()};
  changed = changed || next != lookup_;
  lookup_ = std::move(next);
  return changed;
}

void PluginPool::reset() {
  for (auto& [id, e] : live_) {
    if (e.plugin) {
      e.plugin->shutdown();
      graveyard_.push_back(std::move(e.plugin));
    }
    if (e.slot != doc::kNoPluginSlot) freed_.emplace_back(e.slot, nowSeconds());
  }
  live_.clear();
  stateCache_.clear();
  gesture_.clear();
  std::lock_guard lock(mu_);
  lookup_.clear();
}

Status PluginPool::restart(double sampleRate, uint32_t maxBlockFrames) {
  cfg_.sampleRate = sampleRate;
  cfg_.maxBlockFrames = maxBlockFrames;
  Status all = Ok{};
  for (auto& [id, e] : live_)
    if (e.plugin && !e.plugin->isMissing())
      if (Status s = e.plugin->restart(sampleRate, maxBlockFrames, cfg_.offline); !s.ok()) all = s;
  std::lock_guard lock(mu_);
  for (auto& [id, e] : live_) lookup_[id] = {e.slot, e.plugin->latency()};
  return all;
}

uint32_t PluginPool::slotOf(doc::DeviceId d) const {
  std::lock_guard lock(mu_);
  const auto it = lookup_.find(d.value);
  return it != lookup_.end() ? it->second.first : doc::kNoPluginSlot;
}

uint32_t PluginPool::latencyOf(doc::DeviceId d) const {
  std::lock_guard lock(mu_);
  const auto it = lookup_.find(d.value);
  return it != lookup_.end() ? it->second.second : 0u;
}

PluginPool::PumpResult PluginPool::pump() {
  PumpResult r;
  for (auto& [id, e] : live_) {
    plugins::PluginInstance* inst = e.plugin ? e.plugin->instance() : nullptr;
    if (inst == nullptr) continue;
    const uint32_t flags = inst->pumpMainThread();
    if (flags & plugins::request::kRestart) {
      (void)e.plugin->restart(cfg_.sampleRate, cfg_.maxBlockFrames, cfg_.offline);
      r.relower = true;
    }
    if (flags & (plugins::request::kLatencyChanged | plugins::request::kTailChanged)) {
      const uint32_t before = e.plugin->latency();
      // VST3: a latency change takes effect at a restart (deactivate → activate); CLAP reports it while inactive.
      if (flags & plugins::request::kLatencyChanged)
        (void)e.plugin->restart(cfg_.sampleRate, cfg_.maxBlockFrames, cfg_.offline);
      e.plugin->refreshLatencyAndTail();
      r.relower = r.relower || e.plugin->latency() != before;
    }
    plugins::ParamEdit pe;
    while (inst->requests().popEdit(pe)) r.edits.push_back(Edit{doc::DeviceId{id}, pe.paramId, pe.value, pe.kind});
  }
  if (r.relower) {
    std::lock_guard lock(mu_);
    for (auto& [id, e] : live_) lookup_[id] = {e.slot, e.plugin->latency()};
  }
  return r;
}

Result<std::vector<std::pair<doc::DeviceId, std::string>>> PluginPool::saveStates(const std::string& dir) {
  std::vector<std::pair<doc::DeviceId, std::string>> out;
  const fs::path folder = u8Path(dir) / "plugins";
  for (auto& [id, e] : live_) {
    plugins::PluginInstance* inst = e.plugin ? e.plugin->instance() : nullptr;
    if (inst == nullptr) continue;
    auto st = inst->saveState();
    if (!st.ok() || st->empty()) continue;
    const std::string key = stateKey(*st);
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = folder / (key + ".bin");
    if (!fs::exists(file, ec)) {
      const fs::path tmp = folder / (key + ".bin.tmp");
      {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        f.write(reinterpret_cast<const char*>(st->data()), static_cast<std::streamsize>(st->size()));
        if (!f) return Error{ErrorCode::Io, "could not write the plugin state " + key + ".bin", {}};
      }
      fs::rename(tmp, file, ec);
      if (ec) return Error{ErrorCode::Io, "could not write the plugin state " + key + ".bin: " + ec.message(), {}};
    }
    out.emplace_back(doc::DeviceId{id}, key);
  }
  return out;
}

plugins::HostedPlugin* PluginPool::find(doc::DeviceId d) {
  const auto it = live_.find(d.value);
  return it != live_.end() ? it->second.plugin.get() : nullptr;
}

std::vector<doc::DeviceId> PluginPool::missing() const {
  std::vector<doc::DeviceId> out;
  for (const auto& [id, e] : live_)
    if (e.plugin && e.plugin->isMissing()) out.push_back(doc::DeviceId{id});
  return out;
}

}  // namespace pq::app
