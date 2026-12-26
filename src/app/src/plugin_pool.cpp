// VP.4: the playback link's plugin instances (pq/app/plugin_pool.h).
#include "pq/app/plugin_pool.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <span>
#include <string_view>
#include <utility>
#include <thread>

#include "pq/core/file_io.h"
#include "pq/document/lower.h"
#include "pq/document/plugin_devices.h"
#include "pq/plugins/hosted_plugin.h"
#include "sleep_reasons.h"

// VP.5: the document's pitch-out setting values are the translator's modes.
static_assert(int(pq::doc::PluginPitchOut::Mpe) == int(pq::plugins::PitchOutMode::Mpe) &&
              int(pq::doc::PluginPitchOut::Tuning) == int(pq::plugins::PitchOutMode::Tuning) &&
              int(pq::doc::PluginPitchOut::Raw) == int(pq::plugins::PitchOutMode::Raw) &&
              int(pq::doc::PluginPitchOut::MtsEsp) == int(pq::plugins::PitchOutMode::MtsEsp));

namespace pq::app {

namespace fs = std::filesystem;

namespace {

double nowSeconds() {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

std::string identity(const doc::PluginRef& r) { return r.format + ":" + r.uid; }

// The file a plugin path loads: a .vst3 bundle's Contents/x86_64-win/<name>.vst3, else the file itself.
fs::path binaryOf(const std::string& path) {
  const fs::path p = pathFromUtf8(path);
  std::error_code ec;
  return fs::is_directory(p, ec) ? p / L"Contents" / L"x86_64-win" / p.filename() : p;
}

std::optional<std::vector<uint8_t>> readFile(const fs::path& file) {
  std::ifstream f(file, std::ios::binary);
  if (!f) return std::nullopt;
  return std::vector<uint8_t>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

// BIGSET-1: a state with a refused one behind it: <state> <kept> <u64 size of kept> "PQPSKEPT". `kept` is a whole blob of
// the same plugin (it may hold an older one the same way). Taken apart only where a blob goes into a plugin.
constexpr std::string_view kKeptMark = "PQPSKEPT";

std::vector<uint8_t> withKept(std::vector<uint8_t> state, const std::vector<uint8_t>& kept) {
  if (kept.empty()) return state;
  const uint64_t n = kept.size();
  state.reserve(state.size() + kept.size() + 16);
  state.insert(state.end(), kept.begin(), kept.end());
  for (int i = 0; i < 8; ++i) state.push_back(static_cast<uint8_t>(n >> (8 * i)));
  state.insert(state.end(), kKeptMark.begin(), kKeptMark.end());
  return state;
}

struct SplitState {
  std::span<const uint8_t> state, kept;
};
SplitState splitKept(std::span<const uint8_t> blob) {
  if (blob.size() < 16 || !std::equal(kKeptMark.begin(), kKeptMark.end(), blob.end() - 8, [](char a, uint8_t b) { return static_cast<uint8_t>(a) == b; }))
    return {blob, {}};
  uint64_t n = 0;
  for (size_t i = 0; i < 8; ++i) n |= static_cast<uint64_t>(blob[blob.size() - 16 + i]) << (8 * i);
  if (n == 0 || n >= blob.size() - 16) return {blob, {}};
  const size_t at = blob.size() - 16 - static_cast<size_t>(n);
  const SplitState s{blob.first(at), blob.subspan(at, static_cast<size_t>(n))};
  const std::string who = plugins::stateIdentity(s.state);
  if (who.empty() || who != plugins::stateIdentity(s.kept)) return {blob, {}};  // (the plugin's own bytes)
  return s;
}

// BIGSET-1: which tracks of one document are heard. Made for one pass over the pending devices: the walks over the
// cables behind whyUnheard are done once for all of them.
class Heard {
public:
  explicit Heard(const doc::Project& p) : p_(own_, &p) {}
  bool operator()(const doc::Track& t) { return t.active && why_.why(p_, t, nullptr) == Unheard::No; }

private:
  std::shared_ptr<const char> own_ = std::make_shared<const char>(char{0});  // (what p_ shares: it does not own the document)
  doc::Snapshot p_;
  UnheardTracks why_;
};

}  // namespace

bool pluginSwitchedOff(const doc::Track& t, const doc::Device& d) noexcept {
  const doc::Device* at = &d;
  for (uint32_t depth = 0; at != nullptr && depth <= doc::kMaxGroupDepth; ++depth) {
    if (!at->active) return true;
    if (!at->group.valid()) return false;
    const int32_t i = t.deviceIndex(at->group);
    at = i >= 0 ? t.devices[static_cast<size_t>(i)].get() : nullptr;
  }
  return false;
}

// PB.8 (the header's "deferred"): what a pending device's load needs from the disk, fetched off the main thread, in
// the order asked: its state blob, and its binary read through once so the load on the main thread finds it in the OS
// file cache. No plugin code runs here (the binary is read as data, never loaded). One thread, started with the first
// job, joined by the pool's end; a job holds paths and names only. BIGSET-1: a binary is read for the first device that
// plays it (14 Wider in one set: once), until clear().
struct PluginPool::Prefetch {
  struct Job {
    uint32_t device = 0;
    uint64_t serial = 0;
    std::string who, state;
    fs::path binary;
    std::vector<fs::path> stateFiles;  // the first that exists is the state
  };
  struct Done {
    std::string who, state;
    bool found = false;
    std::vector<uint8_t> blob;
  };
  std::mutex mu;
  std::condition_variable cv;
  // Under mu:
  std::deque<Job> jobs;
  std::map<uint32_t, uint64_t> queued;  // device → its job's serial, until the job is done
  std::map<uint32_t, Done> done;
  std::set<fs::path> read;     // BIGSET-1: the binaries read to their end
  uint64_t binariesRead = 0;
  uint64_t serial = 0;
  uint32_t runningDevice = 0;
  uint64_t running = 0;  // the serial of the job being read (0: none)
  bool quit = false;
  plugins::HostRequests::Waker waker = nullptr;
  void* wakerUser = nullptr;
  // Any thread:
  std::atomic<uint64_t> abandon{0};  // the serial of a job dropped while it ran (its reading stops)
  std::atomic<bool> quitting{false};
  std::thread thread;

  ~Prefetch() {
    {
      std::lock_guard lock(mu);
      quit = true;
      quitting.store(true, std::memory_order_release);
    }
    cv.notify_all();
    if (thread.joinable()) thread.join();
  }

  // ---- main thread ----
  void add(Job j) {
    {
      std::lock_guard lock(mu);
      j.serial = ++serial;
      if (running != 0 && runningDevice == j.device) abandon.store(running, std::memory_order_release);
      std::erase_if(jobs, [&](const Job& o) { return o.device == j.device; });
      queued[j.device] = j.serial;
      done.erase(j.device);
      jobs.push_back(std::move(j));
    }
    if (!thread.joinable()) thread = std::thread([this] { run(); });
    cv.notify_one();
  }
  void drop(uint32_t device) {
    std::lock_guard lock(mu);
    if (running != 0 && runningDevice == device) abandon.store(running, std::memory_order_release);
    std::erase_if(jobs, [&](const Job& j) { return j.device == device; });
    queued.erase(device);
    done.erase(device);
  }
  void first(uint32_t device) {  // its job before the others (its plate is on screen)
    std::lock_guard lock(mu);
    const auto it = std::find_if(jobs.begin(), jobs.end(), [&](const Job& j) { return j.device == device; });
    if (it != jobs.end()) std::rotate(jobs.begin(), it, it + 1);
  }
  void clear() {
    std::lock_guard lock(mu);
    if (running != 0) abandon.store(running, std::memory_order_release);
    jobs.clear();
    queued.clear();
    done.clear();
    read.clear();
  }
  bool busy(uint32_t device) {
    std::lock_guard lock(mu);
    return queued.count(device) != 0;
  }
  // The device's fetched state (found or not), when it is the one asked for: moved out.
  std::optional<Done> result(uint32_t device, const std::string& who, const std::string& state) {
    std::lock_guard lock(mu);
    const auto it = done.find(device);
    if (it == done.end() || it->second.who != who || it->second.state != state) return std::nullopt;
    Done d = std::move(it->second);
    done.erase(it);
    return d;
  }
  void setWaker(plugins::HostRequests::Waker w, void* user) {
    std::lock_guard lock(mu);
    waker = w;
    wakerUser = user;
  }

  // ---- the prefetch thread ----
  bool stopped(uint64_t s) const noexcept {
    return quitting.load(std::memory_order_acquire) || abandon.load(std::memory_order_acquire) == s;
  }
  void run() {
    std::vector<char> chunk(size_t(1) << 20);
    for (;;) {
      Job j;
      bool readBinary = false;
      {
        std::unique_lock lock(mu);
        cv.wait(lock, [&] { return quit || !jobs.empty(); });
        if (quit) return;
        j = std::move(jobs.front());
        jobs.pop_front();
        running = j.serial;
        runningDevice = j.device;
        readBinary = read.count(j.binary) == 0;
      }
      Done d;
      d.who = j.who;
      d.state = j.state;
      for (const fs::path& f : j.stateFiles) {
        if (stopped(j.serial)) break;
        if (auto blob = readFile(f)) {
          d.blob = std::move(*blob);
          d.found = true;
          break;
        }
      }
      if (readBinary) {
        std::ifstream bin(j.binary, std::ios::binary);
        readBinary = static_cast<bool>(bin);
        if (bin)
          while (!stopped(j.serial) && bin.read(chunk.data(), static_cast<std::streamsize>(chunk.size()))) {}
      }
      plugins::HostRequests::Waker w = nullptr;
      void* user = nullptr;
      {
        std::lock_guard lock(mu);
        running = 0;
        const auto q = queued.find(j.device);
        if (q == queued.end() || q->second != j.serial) continue;  // dropped meanwhile
        if (readBinary && !stopped(j.serial)) {
          read.insert(j.binary);
          ++binariesRead;
        }
        queued.erase(q);
        done[j.device] = std::move(d);
        w = waker;
        user = wakerUser;
      }
      if (w != nullptr) w(user);  // the pump whose turn creates it
    }
  }
};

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
  r.noteTuning = d.noteExpressionTuning;
  r.noteTuningVerified = d.noteTuningVerified;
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
  d.noteExpressionTuning = r.noteTuning;
  d.noteTuningVerified = r.noteTuningVerified;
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

PluginPool::PluginPool(const Config& c)
    : cfg_(c),
      slots_(new std::atomic<engine::PluginSlot*>[kMaxPluginSlots]()),
      holds_(new std::shared_ptr<const void>[kMaxPluginSlots]) {}

double PluginPool::now() const { return cfg_.clock != nullptr ? cfg_.clock() : nowSeconds(); }

std::shared_ptr<const void> PluginPool::holdOf(uint32_t index) const {
  if (index >= kMaxPluginSlots) return nullptr;
  std::lock_guard lock(mu_);
  return holds_[index];
}

PluginPool::~PluginPool() {
  prefetch_.reset();  // PB.8: its thread joined first (it calls the waker)
  onMain([this] {  // VP.4b: an offline render's instances are destroyed on the main thread
    stopAll([](uint32_t, const Entry&) { return true; });
    for (auto& [id, e] : live_)
      if (e.plugin) {
        if (beforeShutdown_ && !e.shadow()) beforeShutdown_(doc::DeviceId{id});  // VP.6: its editor closed first
        e.plugin->shutdown();
      }
    graveyard_.clear();
    live_.clear();
  });
}

void PluginPool::stopAll(const std::function<bool(uint32_t, const Entry&)>& which) {  // VP.13a (review L1)
  std::vector<plugins::HostedPlugin*> batch;
  for (auto& [id, e] : live_)
    if (e.plugin && which(id, e)) {
      e.plugin->requestStop();
      batch.push_back(e.plugin.get());
    }
  if (!batch.empty()) plugins::HostedPlugin::awaitStops(batch);
}

void PluginPool::seedStates(const PluginStates& states) {
  // VP.13a (review H1): under the plugin the blob names (plugins::stateIdentity), never under the device alone.
  for (const auto& [id, blob] : states)
    if (const std::string who = plugins::stateIdentity(blob); !who.empty()) stateCache_[{id.value, who}] = blob;
}

void PluginPool::setWaker(plugins::HostRequests::Waker w, void* user) {
  waker_ = w;
  wakerUser_ = user;
  if (prefetch_) prefetch_->setWaker(w, user);
  for (auto& [id, e] : live_)
    if (e.plugin && e.plugin->instance()) e.plugin->instance()->requests().setWaker(w, user);
}

uint32_t PluginPool::takeSlot() {
  const double t = now();
  for (size_t i = 0; i < freed_.size(); ++i)
    if (t - freed_[i].second >= kSlotReuseSeconds) {
      const uint32_t s = freed_[i].first;
      freed_.erase(freed_.begin() + static_cast<std::ptrdiff_t>(i));
      return s;
    }
  return nextSlot_ < kMaxPluginSlots ? nextSlot_++ : doc::kNoPluginSlot;
}

void PluginPool::buryOld() {  // SW.1 (review SW-B-01): when the last image (and the slot table) let go, not on a clock
  std::erase_if(graveyard_, [](const Buried& b) { return b.hold.expired(); });
}

// The state: a removed instance's (an undo) or a seeded one (an offline render: the live state), else the project's
// saved one (VP.4b: else the fallback folder's; PB.8: as the prefetch thread read it, when it did). VP.13a (review H1):
// the cache is keyed by device AND plugin, so a hot-swap's (or its undo's) new plugin never gets the old one's state,
// and each keeps its own across undo / redo.
std::vector<uint8_t> PluginPool::stateFor(uint32_t device, const std::string& who, const std::string& state,
                                          const std::string& name) {
  std::vector<uint8_t> blob;
  if (auto it = stateCache_.find({device, who}); it != stateCache_.end()) {
    blob = std::move(it->second);
    stateCache_.erase(it);
    return blob;
  }
  if (state.empty() || (projectDir_.empty() && fallbackDir_.empty())) return blob;
  bool found = false;
  if (auto fetched = prefetch_ ? prefetch_->result(device, who, state) : std::nullopt; fetched && fetched->found) {
    found = true;
    blob = std::move(fetched->blob);
  } else {  // (BIGSET-1: also one the prefetch did not find: a file that could not be read then may be there now)
    for (const std::string* dir : {&projectDir_, &fallbackDir_}) {
      if (dir->empty()) continue;
      if (auto read = readFile(pathFromUtf8(*dir) / "plugins" / (state + ".bin"))) {
        blob = std::move(*read);
        found = true;
        break;
      }
    }
  }
  if (!found && missingTold_.insert({device, state}).second)  // (once: every autosave asks, the file may be back)
    std::fprintf(stderr, "pqdaw: plugin '%s': its saved state %s.bin is missing\n", name.c_str(), state.c_str());
  return blob;
}

// BIGSET-1: from its first use on the blob is in memory: the file may go (a save without the device prunes it, a
// recovered autosave's folder is deleted once the next one is written) while an undo or a switch-on still needs it.
std::vector<uint8_t> PluginPool::heldState(uint32_t device, const Entry& e) {
  std::vector<uint8_t> blob = stateFor(device, e.key, e.state, e.plugin ? e.plugin->descriptor().name : e.key);
  if (!blob.empty()) stateCache_[{device, e.key}] = blob;
  return blob;
}

uint64_t PluginPool::binariesRead() const {
  if (!prefetch_) return 0;
  std::lock_guard lock(prefetch_->mu);
  return prefetch_->binariesRead;
}

void PluginPool::prefetch(uint32_t id, const doc::Device& d) {
  Prefetch::Job j;
  j.device = id;
  j.who = identity(*d.plugin);
  j.state = d.plugin->state;
  j.binary = binaryOf(d.plugin->path);
  if (!j.state.empty() && stateCache_.count({id, j.who}) == 0)
    for (const std::string* dir : {&projectDir_, &fallbackDir_})
      if (!dir->empty()) j.stateFiles.push_back(pathFromUtf8(*dir) / "plugins" / (j.state + ".bin"));
  if (!prefetch_) {
    prefetch_ = std::make_unique<Prefetch>();
    prefetch_->setWaker(waker_, wakerUser_);
  }
  prefetch_->add(std::move(j));
}

std::unique_ptr<plugins::HostedPlugin> PluginPool::make(const doc::Device& d, Entry& e) {
  const bool shadow = e.shadow();
  const plugins::PluginDescriptor desc = descriptorOf(*d.plugin);
  const std::string who = identity(*d.plugin);
  std::vector<uint8_t> blob = shadow ? stateNow(d.id) : stateFor(d.id.value, who, d.plugin->state, desc.name);
  std::string why;  // BIGSET-1: why it refused its state ("": it did not)
  // VP.4b: state and values before the first activation, so a latency they set is reported from the start.
  double made = 0.0, stateFrom = 0.0, stateTo = 0.0, prepared = 0.0;  // PQ_EDITOR_TIMING
  auto prepare = [&](plugins::PluginInstance& inst) {
    made = nowSeconds();
    inst.requests().setWaker(waker_, wakerUser_);  // (VP.13a, review L3: before it is active)
    stateFrom = nowSeconds();
    if (!blob.empty())
      if (Status s = inst.loadState(splitKept(blob).state); !s.ok()) {
        why = s.error().message.empty() ? std::string("refused") : s.error().message;
        std::fprintf(stderr, "pqdaw: plugin '%s': its state did not load: %s\n", desc.name.c_str(), why.c_str());
      }
    stateTo = nowSeconds();
    // The document's values (its exposed params) win over the state's.
    for (const doc::DeviceValue& v : d.params)
      if (const auto id = doc::pluginParamId(v.name)) inst.setParam(*id, v.value);
    prepared = nowSeconds();
  };
  // BR.S (audit finding 3): watched while it loads (a hang can be quit: PluginInstance::LoadWatch).
  const double t0 = nowSeconds();
  auto h = [&] {
    const plugins::PluginInstance::LoadWatch watch(desc.name);
    return plugins::HostedPlugin::create(desc, cfg_.sampleRate, cfg_.maxBlockFrames, cfg_.offline, prepare);
  }();
  if (std::getenv("PQ_EDITOR_TIMING") != nullptr) {  // (its editor's line, when that opens: EditorHost::openDue)
    const double end = nowSeconds();
    if (made == 0.0) made = prepared = end;  // it was not created
    std::fprintf(stderr, "pqdaw: plugin timing: %s: create %.1f ms, load state %.1f ms (%zu bytes), activate %.1f ms, together %.1f ms\n",
                 desc.name.c_str(), (made - t0) * 1e3, (stateTo - stateFrom) * 1e3, blob.size(), (end - prepared) * 1e3, (end - t0) * 1e3);
  }
  if (!h) {
    std::fprintf(stderr, "pqdaw: plugin '%s' (%s) is missing: %s\n", desc.name.c_str(), desc.path.c_str(),
                 h.error().message.c_str());
    if (!blob.empty() && !shadow) stateCache_[{d.id.value, who}] = std::move(blob);  // kept for when it loads again
    return plugins::HostedPlugin::missing(desc, cfg_.maxBlockFrames);
  }
  std::unique_ptr<plugins::HostedPlugin> p = std::move(*h);
  plugins::PluginInstance& inst = *p->instance();
  p->refreshLatencyAndTail();
  (void)inst.pumpMainThread();  // what loading raised (a latency change) is what refresh just read
  e.kept.clear();  // BIGSET-1
  e.keptWhy.clear();
  e.keptCounts = false;
  e.atOpen.reset();
  e.fresh = true;
  if (!shadow && !why.empty()) {
    refused(e, std::move(blob), why, desc.name);
  } else if (!shadow) {
    const std::span<const uint8_t> kept = splitKept(blob).kept;
    e.kept.assign(kept.begin(), kept.end());
  }
  return p;
}

void PluginPool::refused(Entry& e, std::vector<uint8_t> blob, const std::string& why, const std::string& name) {
  e.kept = std::move(blob);
  e.keptWhy = why;
  e.keptCounts = true;
  e.atOpen.reset();
  if (refusedTold_.insert(e.device.value).second) refused_.push_back(name);
}

std::vector<uint8_t> PluginPool::ownState(Entry& e) {
  plugins::PluginInstance* inst = e.plugin->instance();
  if (e.keptCounts && !e.atOpen) return e.kept;  // (its editor was never open: nothing of the user's is in it)
  Result<std::vector<uint8_t>> st = inst->saveState();
  if (!st.ok() || st->empty()) return e.keptCounts || !e.keptWhy.empty() ? e.kept : std::vector<uint8_t>{};
  if (e.keptCounts && *st == *e.atOpen) return e.kept;
  e.keptCounts = false;
  return withKept(std::move(*st), e.kept);
}

bool PluginPool::keepsRefused() const noexcept {
  return std::any_of(live_.begin(), live_.end(), [](const auto& x) { return x.second.keptCounts; });
}

void PluginPool::userEdited(doc::DeviceId d) {
  if (const auto it = live_.find(d.value); it != live_.end()) it->second.keptCounts = false;
}

Status PluginPool::loadState(doc::DeviceId d, std::vector<uint8_t> blob) {
  const auto it = live_.find(d.value);
  if (it == live_.end() || !it->second.plugin || it->second.plugin->instance() == nullptr)
    return Error{ErrorCode::NotFound, "the plugin has no instance"};
  Entry& e = it->second;
  const SplitState s = splitKept(blob);
  const Status st = e.plugin->loadState(s.state);
  if (st.ok()) {
    e.keptCounts = false;
    if (!s.kept.empty() && (e.fresh || e.kept.empty())) e.kept.assign(s.kept.begin(), s.kept.end());
  } else if (e.fresh && plugins::stateIdentity(blob) == e.key) {
    // A copy's or an imported device's own state, handed over right after the device was added: kept as one it was made from.
    // Into a plugin that has settings of its own a refused preset changes nothing.
    refused(e, std::move(blob), st.error().message, e.plugin->descriptor().name);
    return Ok{};
  }
  return st;
}

std::vector<std::string> PluginPool::takeRefused() { return std::exchange(refused_, {}); }

std::string PluginPool::describeRefused() const {
  std::string out;
  for (const auto& [id, e] : live_) {
    if (e.shadow() || e.kept.empty()) continue;
    out += "  - " + (e.plugin ? e.plugin->descriptor().name : e.key) + " (device " + std::to_string(id) + "): " +
           (e.keptWhy.empty() ? std::string("refused in an earlier session") : e.keptWhy) +
           (e.keptCounts ? "; the saved settings stay in the project\n" : "; changed since: the new settings are saved, the old ones kept behind them\n");
  }
  return out.empty() ? out : "- plugins that did not accept their saved settings:\n" + out;
}

void PluginPool::retire(uint32_t device, Entry& e) {
  if (e.plugin) {
    if (beforeShutdown_ && !e.shadow()) beforeShutdown_(doc::DeviceId{device});  // VP.6: its editor closed, its windows gone
    if (!e.shadow()) {
      plugins::PluginInstance* inst = e.plugin->instance();
      if (inst == nullptr) (void)heldState(device, e);  // BIGSET-1: pending, asleep or missing: what it was to be made from
      else if (std::vector<uint8_t> st = ownState(e); !st.empty()) stateCache_[{device, e.key}] = std::move(st);
    }
    e.plugin->shutdown();
    graveyard_.push_back({std::move(e.plugin), holdOf(e.slot)});
  }
  if (e.slot != doc::kNoPluginSlot) freed_.emplace_back(e.slot, now());
}

bool PluginPool::sync(const doc::Project& p, bool mayDefer) {
  bool changed = false;
  onMain([&] { changed = syncHere(p, mayDefer); });
  return changed;
}

// BR.S: the device's slot and instance (what sync did inline for every new device).
void PluginPool::create(const doc::Device& d, Entry& e) {
  e.slot = takeSlot();
  e.key = identity(*d.plugin);
  e.state = d.plugin->state;
  e.plugin = e.pending || e.asleep ? plugins::HostedPlugin::missing(descriptorOf(*d.plugin), cfg_.maxBlockFrames) : make(d, e);
  e.movedAt = -1.0;  // BR22.Q
  if (e.slot != doc::kNoPluginSlot) {
    // SW.1: a new token for the index (the previous occupant's stays with the images that hold it), then the slot.
    std::lock_guard lock(mu_);
    holds_[e.slot] = std::make_shared<const char>(char{0});
    slots_[e.slot].store(&e.plugin->slot(), std::memory_order_release);
  }
  e.plugin->setPitchOut(static_cast<plugins::PitchOutMode>(doc::pluginPitchOut(d)));  // VP.5
  const auto ch = mtsChannels_.find(d.id.value);  // VP.11
  e.plugin->setMts(mtsOut_, ch != mtsChannels_.end() ? ch->second : uint8_t{0});
}

// BR22.Q (the header's "shadows").
uint32_t PluginPool::shadowKey(doc::DeviceId d, doc::TrackId by) {
  std::lock_guard lock(mu_);
  return shadowKeys_.try_emplace({d.value, by.value}, kShadowKeys + static_cast<uint32_t>(shadowKeys_.size())).first->second;
}

std::pair<uint32_t, uint32_t> PluginPool::shadowLookup(doc::DeviceId d, doc::TrackId by) const {
  std::lock_guard lock(mu_);
  const auto k = shadowKeys_.find({d.value, by.value});
  const auto it = k != shadowKeys_.end() ? lookup_.find(k->second) : lookup_.end();
  return it != lookup_.end() ? it->second : std::pair<uint32_t, uint32_t>{doc::kNoPluginSlot, 0u};
}

uint32_t PluginPool::shadowSlotOf(doc::DeviceId d, doc::TrackId by) const { return shadowLookup(d, by).first; }
uint32_t PluginPool::shadowLatencyOf(doc::DeviceId d, doc::TrackId by) const { return shadowLookup(d, by).second; }

plugins::HostedPlugin* PluginPool::findShadow(doc::DeviceId d, doc::TrackId by) {
  for (auto& [id, e] : live_)
    if (e.device == d && e.by == by && e.shadow()) return e.plugin.get();
  return nullptr;
}

std::vector<uint8_t> PluginPool::stateNow(doc::DeviceId d) {
  const std::vector<doc::DeviceId> one{d};
  PluginStates s = captureStates(&one);
  return s.empty() ? std::vector<uint8_t>{} : std::move(s.front().second);
}

void PluginPool::takeState(Entry& e) {
  e.movedAt = -1.0;
  if (!e.plugin || e.plugin->instance() == nullptr) return;  // (made from it when it is made)
  if (const auto own = live_.find(e.device.value); own != live_.end() && own->second.keptCounts) return;  // BIGSET-1: refused
  const std::vector<uint8_t> blob = stateNow(e.device);
  const std::span<const uint8_t> want = splitKept(blob).state;
  if (want.empty()) return;
  if (const auto has = e.plugin->instance()->saveState(); has.ok() && std::ranges::equal(*has, want)) return;  // (a load costs a block)
  if (Status s = e.plugin->loadState(want); !s.ok())
    std::fprintf(stderr, "pqdaw: plugin '%s': its copy for Resampling did not take its state: %s\n",
                 e.plugin->descriptor().name.c_str(), s.error().message.c_str());
}

void PluginPool::followState(doc::DeviceId d) {
  for (auto& [id, e] : live_)
    if (e.shadow() && e.device == d) takeState(e);
}

std::vector<std::string> PluginPool::failedShadows() const {
  std::vector<std::string> out;
  for (const auto& [id, e] : live_) {
    if (!e.shadow() || e.pending || !e.plugin || !e.plugin->isMissing()) continue;
    const auto own = live_.find(e.device.value);
    if (own != live_.end() && own->second.plugin && !own->second.plugin->isMissing()) out.push_back(e.plugin->descriptor().name);
  }
  return out;
}

bool PluginPool::createShadows(const doc::Project& p) {
  bool made = false;
  for (auto& [id, e] : live_) {
    if (!e.shadow() || !e.pending) continue;
    const doc::Device* d = doc::findDevice(p, e.device).device;
    if (d == nullptr || !doc::isPluginDevice(*d) || !d->plugin) continue;  // (gone: the next sync retires it)
    createEntry(id, *d, e);
    made = true;
  }
  if (made) {
    std::lock_guard lock(mu_);
    for (const auto& [id, x] : live_) lookup_[id] = {x.slot, x.plugin->latency()};
  }
  return made;
}

bool PluginPool::pending(doc::DeviceId d) const {
  const auto it = live_.find(d.value);
  return it != live_.end() && it->second.pending;
}

std::vector<doc::DeviceId> PluginPool::pendingDevices() const {
  std::vector<doc::DeviceId> out;
  if (pendingCount_ != 0)
    for (const auto& [id, e] : live_)
      if (e.pending && !e.shadow()) out.push_back(e.device);
  return out;
}

bool PluginPool::asleep(doc::DeviceId d) const {
  const auto it = live_.find(d.value);
  return it != live_.end() && it->second.asleep;
}

bool PluginPool::needsPump() const noexcept {
  return !graveyard_.empty() || std::any_of(live_.begin(), live_.end(), [](const auto& x) { return !x.second.asleep; });
}

void PluginPool::setPending(uint32_t id, const doc::Device& d, Entry& e) {
  if (pendingCount_ == 0) batchDone_ = 0;
  ++pendingCount_;
  e.asleep = false;
  e.pending = true;
  e.painted = false;
  e.pumps = 0;
  e.since = nowSeconds();
  if (e.plugin && !e.shadow() && cfg_.deferCreate && !cfg_.offline) prefetch(id, d);  // (a new one's: syncHere, in order)
}

// (Its placeholder stays until the instance is there.) Never inside a command or an undo where creates are deferred.
void PluginPool::wakeEntry(uint32_t id, const doc::Device& d, Entry& e) {
  setPending(id, d, e);
  if (!cfg_.deferCreate || cfg_.offline) createEntry(id, d, e);
}

void PluginPool::need(doc::DeviceId d, const doc::Project& p) {
  const auto it = live_.find(d.value);
  if (it == live_.end() || !it->second.asleep) return;
  const doc::Device* dev = doc::findDevice(p, d).device;
  if (dev == nullptr || !doc::isPluginDevice(*dev) || !dev->plugin || identity(*dev->plugin) != it->second.key) return;
  it->second.asked = true;
  onMain([&] { wakeEntry(d.value, *dev, it->second); });
  if (prefetch_) prefetch_->first(d.value);
  {
    std::lock_guard lock(mu_);
    lookup_[d.value] = {it->second.slot, it->second.plugin->latency()};
  }
  if (waker_ != nullptr) waker_(wakerUser_);
}

void PluginPool::placeholderShown(doc::DeviceId d) {
  const auto it = live_.find(d.value);
  if (it == live_.end() || !it->second.pending || it->second.painted) return;
  it->second.painted = true;
  if (prefetch_) prefetch_->first(d.value);
  if (waker_ != nullptr) waker_(wakerUser_);  // the pump that creates it
}

void PluginPool::framePresented() {
  if (framed_) return;
  framed_ = true;
  if (pendingCount_ != 0 && waker_ != nullptr) waker_(wakerUser_);  // the pump whose turn it is now
}

void PluginPool::createEntry(uint32_t id, const doc::Device& d, Entry& e) {
  graveyard_.push_back({std::move(e.plugin), holdOf(e.slot)});
  if (e.slot != doc::kNoPluginSlot) freed_.emplace_back(e.slot, now());
  e.pending = false;
  --pendingCount_;
  ++batchDone_;
  heldSince_ = -1.0;
  const double from = nowSeconds();
  create(d, e);
  took_[e.key] = nowSeconds() - from;
  if (prefetch_) prefetch_->drop(id);
  if (!e.shadow())  // BR22.Q: a shadow made before its original had a state takes it
    for (auto& [sid, s] : live_)
      if (s.shadow() && s.device == e.device) s.movedAt = now();
}

// BIGSET-1: the pending device that goes next: the lowest class (its editor asked for; heard and painted; heard; not heard
// and painted; not heard), in it the first by id that is due. 0: none now — while that class waits (for its files to be
// read, for its first moments to pass) no later one goes before it.
uint32_t PluginPool::nextPending(const doc::Project& p) {
  const double t = nowSeconds();
  Heard heard(p);
  std::map<uint32_t, const doc::Track*> trackOf;  // (one walk: findDevice for each would be one of the whole project each)
  doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track& on) {
    if (doc::isPluginDevice(d) && d.plugin) trackOf.emplace(d.id.value, &on);
  });
  uint32_t pick = 0, best = UINT32_MAX;
  for (const auto& [id, e] : live_) {
    if (!e.pending) continue;
    const auto at = trackOf.find(e.device.value);
    if (at == trackOf.end()) continue;  // (gone: the next sync retires it)
    const uint32_t rank = e.asked ? 0u : (heard(*at->second) ? 1u : 3u) + (e.painted ? 0u : 1u);
    if (rank > best) continue;
    if (rank < best) {
      best = rank;
      pick = 0;
    }
    if (pick != 0) continue;
    if (!e.asked && !e.painted && !(e.pumps >= 2 && t - e.since >= kDeferSeconds)) continue;
    if (prefetch_ && prefetch_->busy(id)) continue;  // its files are still being read
    pick = id;
  }
  return pick;
}

bool PluginPool::handHolds(const Entry& e) {
  const auto last = took_.find(e.key);
  if (!handBusy_ || noFrames_ || e.asked || batchDone_ + pendingCount_ < 2 || (last != took_.end() && last->second < cfg_.shortLoad)) {
    heldSince_ = -1.0;
    return false;
  }
  const double t = nowSeconds();
  if (heldSince_ < 0.0) heldSince_ = t;
  return t - heldSince_ < cfg_.handSeconds;
}

// The due pending device's instance (one per call, when it is its turn: the header's "deferred"): its placeholder goes
// as a hot-swapped instance does (the images that name its slot keep it alive), the real one takes a slot of its own.
// A pump that creates nothing wakes nobody: the next comes with a painted plate (placeholderShown), a finished
// prefetch, a presented frame (framePresented) or the app's poll (50 ms while the pool has devices).
// BIGSET-1: with Config::announce the turn after a create only names the next one: the frame that shows its name is the
// frame between the two.
void PluginPool::createPending(const doc::Project& p, PumpResult& r) {
  if (pendingCount_ == 0) {
    announced_ = 0;
    return;
  }
  for (auto& [id, e] : live_)
    if (e.pending) ++e.pumps;
  const double t = nowSeconds();
  uint32_t pick = 0;
  if (announced_ != 0) {
    ++announcedPumps_;
    if (!framed_ && !noFrames_ && !(t - announcedAt_ >= kFrameSeconds && announcedPumps_ >= kFramePumps)) return;
    if (const auto it = live_.find(announced_); it != live_.end() && it->second.pending) pick = announced_;
    if (pick != 0 && handHolds(live_.at(pick))) return;  // (it stays the one that is named)
    announced_ = 0;
  } else if (!framed_ && !(cfg_.announce && noFrames_) && t - lastCreate_ < cfg_.turnSeconds) {
    return;
  }
  if (pick != 0 || !cfg_.announce) {
    if (pick == 0) {
      pick = nextPending(p);
      if (pick == 0 || handHolds(live_.at(pick))) return;
    }
    Entry& e = live_.at(pick);
    const doc::DeviceLoc at = doc::findDevice(p, e.device);
    if (at.device == nullptr || !doc::isPluginDevice(*at.device) || !at.device->plugin) return;  // (gone: the next sync retires it)
    createEntry(pick, *at.device, e);
    if (!e.shadow()) r.made = e.device;  // VS.54
    r.arrived = r.arrived || !pluginSwitchedOff(*at.track, *at.device);  // (one that is off plays in no image)
    lastCreate_ = nowSeconds();
    framed_ = false;
    std::lock_guard lock(mu_);
    for (const auto& [id, x] : live_) lookup_[id] = {x.slot, x.plugin->latency()};
  }
  if (!cfg_.announce || pendingCount_ == 0) return;
  if (const uint32_t next = nextPending(p); next != 0) {
    announced_ = next;
    announcedAt_ = nowSeconds();
    announcedPumps_ = 0;
    framed_ = false;
    r.loading = "Loading " + live_.at(next).plugin->descriptor().name + " (" + std::to_string(batchDone_ + 1) + " of " +
                std::to_string(batchDone_ + pendingCount_) + ")";
  }
}

bool PluginPool::syncHere(const doc::Project& p, bool mayDefer) {
  bool changed = false;
  std::map<uint32_t, const doc::Device*> want;
  std::map<uint32_t, const doc::Track*> trackOf;  // BIGSET-1
  std::set<uint32_t> off;                         // BIGSET-1: switched off (the header's "asleep")
  doc::forEachDevice(p, [&](const doc::Device& d, const doc::Track& t) {
    if (!doc::isPluginDevice(d) || !d.plugin) return;
    want.emplace(d.id.value, &d);
    trackOf.emplace(d.id.value, &t);
    if (pluginSwitchedOff(t, d)) off.insert(d.id.value);
  });
  std::map<uint32_t, doc::TrackId> shadowBy;  // BR22.Q: (their keys come after every device's: made after their originals)
  for (const doc::ResampleShadow& s : doc::resampleShadows(p, !cfg_.offline, takes_))
    for (const doc::TrackId t : s.route)
      if (const doc::Track* track = doc::findTrackPtr(p, t); track != nullptr)
        for (const doc::DevicePtr& d : track->devices)
          if (doc::isPluginDevice(*d) && d->plugin && off.count(d->id.value) == 0) {
            const uint32_t key = shadowKey(d->id, s.by);
            want.emplace(key, d.get());
            trackOf.emplace(key, track);
            shadowBy.emplace(key, s.by);
          }
  auto goes = [&](uint32_t id, const Entry& e) {
    const auto w = want.find(id);
    return w == want.end() || identity(*w->second->plugin) != e.key;
  };
  stopAll(goes);  // VP.13a (review L1): their stop_processing on the audio thread, all at once
  for (auto it = live_.begin(); it != live_.end();) {
    if (goes(it->first, it->second)) {
      if (it->second.pending) --pendingCount_;
      retire(it->first, it->second);  // (before the drop: the state it was to be made from may be there)
      if (prefetch_) prefetch_->drop(it->first);
      it = live_.erase(it);
      changed = true;
    } else {
      ++it;
    }
  }
  // BIGSET-1: switched on: it is created now; switched off before its turn came: not at all.
  for (auto& [id, e] : live_) {
    if (e.shadow()) continue;
    const bool isOff = off.count(id) != 0;
    if (e.asleep && !isOff) {
      wakeEntry(id, *want.at(id), e);
      changed = true;
    } else if (e.pending && isOff && !e.asked) {
      e.pending = false;
      e.asleep = true;
      --pendingCount_;
      if (prefetch_) prefetch_->drop(id);
    }
  }
  std::vector<uint32_t> fetch;  // BIGSET-1: the new pending ones
  for (const auto& [id, d] : want) {
    if (live_.count(id) != 0) continue;
    Entry e;
    e.device = d->id;
    if (const auto by = shadowBy.find(id); by != shadowBy.end()) e.by = by->second;
    // BR.S: a command's new device waits for its instance behind a placeholder (the header comment).
    e.asleep = off.count(id) != 0;  // BIGSET-1: at an undo and in an offline pool too
    if (!e.asleep && mayDefer && cfg_.deferCreate && !cfg_.offline) setPending(id, *d, e);
    create(*d, e);
    if (e.pending && !e.shadow()) fetch.push_back(id);
    live_.emplace(id, std::move(e));
    changed = true;
  }
  // PB.8: their states and binaries read off this thread. BIGSET-1: in the order they are created.
  if (fetch.size() > 1) {
    Heard heard(p);
    std::stable_partition(fetch.begin(), fetch.end(), [&](uint32_t id) { return heard(*trackOf.at(id)); });
  }
  for (const uint32_t id : fetch) prefetch(id, *want.at(id));
  if (pendingCount_ != 0 && waker_ != nullptr) waker_(wakerUser_);  // (the pump that creates them)
  for (const auto& [id, d] : want)  // VP.5: the document's pitch out (the next block plays it)
    if (auto it = live_.find(id); it != live_.end() && it->second.plugin) {
      it->second.plugin->setPitchOut(static_cast<plugins::PitchOutMode>(doc::pluginPitchOut(*d)));
      const auto ch = mtsChannels_.find(d->id.value);  // VP.11
      it->second.plugin->setMts(mtsOut_, ch != mtsChannels_.end() ? ch->second : uint8_t{0});
    }
  buryOld();
  std::lock_guard lock(mu_);
  std::map<uint32_t, std::pair<uint32_t, uint32_t>> next;
  for (const auto& [id, e] : live_) next[id] = {e.slot, e.plugin->latency()};
  changed = changed || next != lookup_;
  lookup_ = std::move(next);
  return changed;
}

void PluginPool::setMts(const engine::MtsOutput* out, std::map<uint32_t, uint8_t> channels) {  // VP.11
  mtsOut_ = out;
  mtsChannels_ = std::move(channels);
  for (auto& [id, e] : live_)
    if (e.plugin) {
      const auto ch = mtsChannels_.find(e.device.value);
      e.plugin->setMts(mtsOut_, ch != mtsChannels_.end() ? ch->second : uint8_t{0});
    }
}

void PluginPool::reset() {
  onMain([this] { resetHere(); });
}

void PluginPool::resetHere() {
  stopAll([](uint32_t, const Entry&) { return true; });
  for (auto& [id, e] : live_) {
    if (e.plugin) {
      if (beforeShutdown_ && !e.shadow()) beforeShutdown_(doc::DeviceId{id});
      e.plugin->shutdown();
      graveyard_.push_back({std::move(e.plugin), holdOf(e.slot)});
    }
    if (e.slot != doc::kNoPluginSlot) freed_.emplace_back(e.slot, now());
  }
  live_.clear();
  pendingCount_ = 0;
  batchDone_ = 0;
  announced_ = 0;
  refused_.clear();
  refusedTold_.clear();
  if (prefetch_) prefetch_->clear();
  stateCache_.clear();
  missingTold_.clear();
  gesture_.clear();
  std::lock_guard lock(mu_);
  lookup_.clear();
  shadowKeys_.clear();
}

Status PluginPool::restart(double sampleRate, uint32_t maxBlockFrames) {
  cfg_.sampleRate = sampleRate;
  cfg_.maxBlockFrames = maxBlockFrames;
  Status all = Ok{};
  onMain([&] {
    stopAll([](uint32_t, const Entry&) { return true; });
    for (auto& [id, e] : live_)
      if (e.plugin && !e.plugin->isMissing())
        if (Status s = e.plugin->restart(sampleRate, maxBlockFrames, cfg_.offline); !s.ok()) all = s;
  });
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

PluginPool::PumpResult PluginPool::pump(const doc::Project* current) {
  namespace rq = plugins::request;
  PumpResult r;
  if (current != nullptr) createPending(*current, r);  // BR.S: a deferred device's instance
  for (auto& [id, e] : live_) {
    plugins::PluginInstance* inst = e.plugin ? e.plugin->instance() : nullptr;
    if (inst == nullptr) continue;
    const uint32_t flags = inst->pumpMainThread();
    const uint32_t before = e.plugin->latency();
    // VP.13a (review M1): at most one restart per instance per pump. kRestart (VST3 kReloadComponent / kIoChanged,
    // CLAP request_restart / ports rescan) restarts and reads the buses again (review L5). A VST3 kLatencyChanged
    // restarts only when the latency it reports really differs (the new value takes effect at the restart); a CLAP
    // latency.changed is legal only while inactive (in activate): the value is just read again. What a restart's own
    // activation announces is taken by restart() itself, so a plugin announcing its latency in every activate does not
    // restart forever.
    const bool latencyMoved = (flags & rq::kLatencyChanged) != 0 && inst->format() == plugins::PluginFormat::Vst3 &&
                              inst->latency() != before;
    if ((flags & rq::kRestart) != 0 || latencyMoved) {
      (void)e.plugin->restart(cfg_.sampleRate, cfg_.maxBlockFrames, cfg_.offline, (flags & rq::kRestart) != 0);
      r.relower = r.relower || (flags & rq::kRestart) != 0;
    }
    if ((flags & (rq::kLatencyChanged | rq::kTailChanged)) != 0) e.plugin->refreshLatencyAndTail();
    r.relower = r.relower || e.plugin->latency() != before;
    // Review M4: a param list that changed is read again (CLAP rescan INFO); values that changed in the plugin (its own
    // preset browser, a state load) are re-read by the link into the document.
    bool moved = (flags & (rq::kStateDirty | rq::kParamsChanged)) != 0;  // AF.0
    if ((flags & rq::kParamInfoChanged) != 0) e.plugin->rebuildParams();
    r.stateDirty = r.stateDirty || (!e.shadow() && (flags & rq::kStateDirty) != 0);  // AU.2
    if ((flags & rq::kParamsChanged) != 0) {
      if (!e.shadow()) r.paramsChanged.push_back(doc::DeviceId{id});
      e.plugin->controllerHeard();  // its own values win over what the host sent before
    }
    if (moved && !e.shadow())  // BR22.Q: its shadows take the state once it is still
      for (auto& [sid, s] : live_)
        if (s.shadow() && s.device == e.device) s.movedAt = now();
    // Review M5: CLAP request_process / params.request_flush while active: the next block calls it even when idle.
    // BR22.M: and an open editor's plugin in every block: a click on its keys or a preview sounds while all is stopped.
    const bool open = inst->editorOpen();
    e.plugin->setEditorOpen(open);
    e.fresh = false;  // BIGSET-1
    const bool openBefore = e.keptCounts && e.atOpen.has_value();  // (what opening an editor raises is not a change)
    if (openBefore && moved) e.keptCounts = false;
    if ((flags & (rq::kProcess | rq::kParamFlush)) != 0) {
      e.plugin->wake();
      r.wake = true;
    }
    r.wake = r.wake || open;
    plugins::ParamEdit pe;
    while (inst->requests().popEdit(pe)) {
      // Review M3: what the processor reported, told to the VST3 edit controller (its editor shows it).
      if (pe.kind == plugins::ParamEdit::Kind::Output) inst->setControllerParam(pe.paramId, pe.value);
      if (e.shadow()) continue;  // BR22.Q: (no editor: nothing of its own to tell the document)
      moved = moved || pe.kind == plugins::ParamEdit::Kind::Value;
      if (openBefore && pe.kind != plugins::ParamEdit::Kind::Output) e.keptCounts = false;  // BIGSET-1
      if (pe.kind == plugins::ParamEdit::Kind::Value)  // BR22.Q: a knob in the editor, exposed or not
        for (auto& [sid, s] : live_)
          if (s.shadow() && s.device == e.device && !s.pending && s.plugin->instance() != nullptr)
            s.plugin->instance()->setParam(pe.paramId, pe.value);
      r.edits.push_back(Edit{doc::DeviceId{id}, pe.paramId, pe.value, pe.kind});
    }
    if (e.keptCounts && open && !e.atOpen) {  // BIGSET-1: what a change in the editor is told by
      Result<std::vector<uint8_t>> st = inst->saveState();
      e.atOpen = st.ok() ? std::move(*st) : std::vector<uint8_t>{};
    }
    if (moved && !e.shadow()) r.stateMoved.push_back(doc::DeviceId{id});
    (void)e.plugin->syncController();  // review M3: the host's values the processor was given
  }
  for (auto& [id, e] : live_)  // BR22.Q
    if (e.shadow() && e.movedAt >= 0.0 && now() - e.movedAt >= kFollowSeconds) takeState(e);
  buryOld();
  if (r.relower) {
    std::lock_guard lock(mu_);
    for (auto& [id, e] : live_) lookup_[id] = {e.slot, e.plugin->latency()};
  }
  return r;
}

void PluginPool::pumpOffline() {  // VP.13a (review M13)
  onMain([this] { (void)pump(); });
}

PluginStates PluginPool::captureStates(const std::vector<doc::DeviceId>* only) {
  PluginStates out;
  for (auto& [id, e] : live_) {
    if (e.shadow()) continue;  // BR22.Q: (its original's)
    if (only != nullptr && std::find(only->begin(), only->end(), doc::DeviceId{id}) == only->end()) continue;
    plugins::PluginInstance* inst = e.plugin ? e.plugin->instance() : nullptr;
    if (inst != nullptr)
      if (std::vector<uint8_t> st = ownState(e); !st.empty()) {  // BIGSET-1: or the one it refused
        out.emplace_back(doc::DeviceId{id}, std::move(st));
        continue;
      }
    // PB.8, BIGSET-1: pending or asleep: what it will be created from (no load is forced). AU.2: a missing plugin, or one
    // whose saveState failed: the state it was loaded with goes on (Save As to another folder would otherwise drop it).
    if (auto blob = heldState(id, e); !blob.empty()) out.emplace_back(doc::DeviceId{id}, std::move(blob));
  }
  return out;
}

Result<std::vector<std::pair<doc::DeviceId, std::string>>> writePluginStates(const std::string& dir,
                                                                             const PluginStates& states) {
  std::vector<std::pair<doc::DeviceId, std::string>> out;
  const fs::path folder = pathFromUtf8(dir) / "plugins";
  for (const auto& [id, blob] : states) {
    if (blob.empty()) continue;
    const std::string key = stateKey(blob);
    std::error_code ec;
    fs::create_directories(folder, ec);
    const fs::path file = folder / (key + ".bin");
    // Content-addressed: a file of the right size holds it (AU.2: a short one, from an interrupted write, is rewritten).
    if (const auto size = fs::file_size(file, ec); ec || size != blob.size())
      if (Status w = writeFileAtomic(file, blob.data(), blob.size()); !w)
        return Error{ErrorCode::Io, "could not write the plugin state " + key + ".bin: " + w.error().message, {}};
    out.emplace_back(id, key);
  }
  return out;
}

void prunePluginStates(const std::string& dir, const doc::Project& saved) {
  std::vector<std::string> keep;
  doc::forEachDevice(saved, [&](const doc::Device& d, const doc::Track&) {
    if (d.plugin && !d.plugin->state.empty()) keep.push_back(d.plugin->state);
  });
  std::sort(keep.begin(), keep.end());
  std::error_code ec;
  for (fs::directory_iterator it(pathFromUtf8(dir) / "plugins", ec), end; !ec && it != end; it.increment(ec)) {
    const fs::path& f = it->path();
    if (f.extension() != ".bin") continue;
    if (!std::binary_search(keep.begin(), keep.end(), f.stem().string())) {
      std::error_code rm;
      fs::remove(f, rm);
    }
  }
}

plugins::HostedPlugin* PluginPool::find(doc::DeviceId d) {
  const auto it = live_.find(d.value);
  return it != live_.end() ? it->second.plugin.get() : nullptr;
}

std::vector<doc::DeviceId> PluginPool::missing() const {
  std::vector<doc::DeviceId> out;
  for (const auto& [id, e] : live_)
    if (e.plugin && e.plugin->isMissing() && !e.pending && !e.asleep && !e.shadow())  // (BR.S: pending is not missing)
      out.push_back(doc::DeviceId{id});
  return out;
}

}  // namespace pq::app
