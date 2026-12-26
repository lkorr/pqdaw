#include "pq/media/sample_pool.h"

#include <windows.h>

#include <algorithm>
#include <cstring>
#include <system_error>

#include "file_io.h"
#include "temp_files.h"
#include "pq/media/decoder.h"
#include "pq/media/hash.h"
#include "pq/media/pcm.h"
#include "pq/media/probe.h"

namespace pq::media {

// ---- StreamPool (non-inline parts) --------------------------------------------------------------------------------

namespace detail {
const float* zeroFrames() noexcept {
  alignas(64) static const float zeros[kMaxSpanFrames + 2 * kSampleGuardFrames] = {};
  return zeros;
}
}  // namespace detail

StreamPool::StreamPool(uint32_t slots, uint32_t ringFloats) : slotCount_(slots), ringFloats_(ringFloats) {
  slots_ = new Slot[slots];
  const std::size_t bytes = std::size_t{slots} * ringFloats * sizeof(float);
  if (bytes) {
    ringBase_ = static_cast<float*>(VirtualAlloc(nullptr, bytes, MEM_RESERVE, PAGE_READWRITE));
    if (!ringBase_) throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), "StreamPool: reserve");
  }
  for (uint32_t i = slots; i-- > 0;) pushFree(i);
}

StreamPool::~StreamPool() {
  if (ringBase_) VirtualFree(ringBase_, 0, MEM_RELEASE);
  delete[] slots_;
}

uint32_t StreamPool::freeSlots() const noexcept {
  uint32_t n = 0;
  for (uint32_t i = static_cast<uint32_t>(freeHead_.load(std::memory_order_acquire)); i != kNone && n <= slotCount_;
       i = slots_[i].nextFree.load(std::memory_order_relaxed))
    ++n;
  return n;
}

bool StreamPool::addPrefetch(uint32_t source, int64_t frame, Direction dir, uint32_t channels, int64_t frames) noexcept {
  for (Prefetch& p : prefetch_) {
    uint32_t expected = 0;
    if (!p.state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) continue;
    const StreamId id = claimSlot(source, frame, dir, channels, frames);
    if (!id.valid()) {
      p.state.store(0, std::memory_order_release);
      return false;
    }
    p.source = source;
    p.frame = frame;
    p.dir = dir;
    p.id = id;
    prefetchCount_.fetch_add(1, std::memory_order_acq_rel);
    p.state.store(2, std::memory_order_release);
    return true;
  }
  return false;
}

void StreamPool::clearPrefetches() noexcept {
  for (Prefetch& p : prefetch_) {
    uint32_t expected = 2;
    if (!p.state.compare_exchange_strong(expected, 3, std::memory_order_acq_rel)) continue;
    release(p.id);
    p.state.store(0, std::memory_order_release);
    prefetchCount_.fetch_sub(1, std::memory_order_acq_rel);
  }
}

// ---- pool internals -------------------------------------------------------------------------------------------------

// Where a streamed sample's frames are read from: the original PCM file, or its decoded .f32 cache.
struct SamplePool::Source {
  detail::File file;  // overlapped
  PcmEncoding pcm = PcmEncoding::None;
  bool bigEndian = false;
  uint64_t dataOffset = 0;
  uint32_t blockAlign = 0;
  uint32_t channels = 0;
  int64_t frames = 0;
};

namespace {

constexpr uint32_t kStagingBytes = 256u << 10;
constexpr uint32_t kMaxInflight = 32;
constexpr uint32_t kCacheHeaderBytes = 4096;
constexpr char kCacheMagic[8] = {'P', 'Q', 'D', 'E', 'C', 'F', '3', '2'};

struct CacheHeader {
  char magic[8];
  uint32_t version;
  uint32_t channels;
  uint32_t sampleRate;
  uint32_t reserved;
  uint64_t frames;
  uint64_t sourceSize;
  uint64_t sourceHash;
  int64_t sourceMtime;  // version 2 (M5 review H2): the source's last-write time, part of the cache key
};
constexpr uint32_t kCacheVersion = 2;

std::string hex(uint64_t v) {
  static const char* d = "0123456789abcdef";
  std::string s(16, '0');
  for (int i = 15; i >= 0; --i, v >>= 4) s[static_cast<std::size_t>(i)] = d[v & 15];
  return s;
}

std::string identityKey(const std::filesystem::path& path, const FileIdentity& id) {
  std::string k;
  if (id.hasFileId()) {
    k = hex(id.volumeSerial);
    for (uint8_t b : id.fileId) k += hex(b).substr(14);
  } else {
    k = detail::pathUtf8(std::filesystem::absolute(path));
  }
  return k + ':' + hex(id.size) + ':' + hex(static_cast<uint64_t>(id.mtime));
}

std::filesystem::path defaultCacheDir() {
  wchar_t buf[MAX_PATH];
  const DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
  std::filesystem::path base = (n > 0 && n < MAX_PATH) ? std::filesystem::path(buf) : std::filesystem::temp_directory_path();
  return base / "pqdaw" / "decoded";
}

// Planar storage with guard frames for `frames` frames per channel.
std::unique_ptr<Residency> allocResidency(const SampleInfo& info, int64_t residentFrames) {
  auto r = std::make_unique<Residency>();
  const std::size_t stride = static_cast<std::size_t>(residentFrames) + 2 * kSampleGuardFrames;
  r->storage = AlignedBuffer<float>(stride * info.channels);
  r->view.frames = static_cast<int64_t>(info.frames);
  r->view.residentFrames = residentFrames;
  r->view.channels = info.channels;
  r->view.sampleRate = info.sampleRate;
  for (uint32_t c = 0; c < info.channels; ++c) r->view.data[c] = r->storage.data() + c * stride + kSampleGuardFrames;
  return r;
}

uint64_t residencyBytes(const Residency& r) { return r.storage.size() * sizeof(float); }

// Decodes up to `frames` frames from the decoder's position into r's channels at `at`.
Result<int64_t> decodeInto(Decoder& d, Residency& r, int64_t at, int64_t frames) {
  float* ptrs[kMaxStreamChannels];
  int64_t done = 0;
  while (done < frames) {
    for (uint32_t c = 0; c < r.view.channels; ++c) ptrs[c] = const_cast<float*>(r.view.data[c]) + at + done;
    auto got = d.read(ptrs, static_cast<uint64_t>(std::min<int64_t>(frames - done, 1 << 16)));
    if (!got) return std::move(got).error();
    if (*got == 0) break;
    done += static_cast<int64_t>(*got);
  }
  return done;
}

Status writeAll(HANDLE h, const void* p, std::size_t n, const std::filesystem::path& path) {
  const auto* b = static_cast<const uint8_t*>(p);
  while (n > 0) {
    DWORD wrote = 0;
    const DWORD chunk = static_cast<DWORD>(std::min<std::size_t>(n, 1u << 30));
    if (!WriteFile(h, b, chunk, &wrote, nullptr) || wrote == 0) return detail::ioError(path, "cannot write");
    b += wrote;
    n -= wrote;
  }
  return Ok{};
}

// Deletes the least recently written .f32 files until the directory fits `limit` (keeping `keep`), and what crashes left.
void trimCache(const std::filesystem::path& dir, uint64_t limit, const std::filesystem::path& keep) {
  if (limit == 0) return;
  struct F {
    std::filesystem::path p;
    uint64_t size;
    std::filesystem::file_time_type t;
  };
  std::vector<F> files;
  uint64_t total = 0;
  std::error_code ec;
  for (const auto& e : std::filesystem::directory_iterator(dir, ec)) {
    if (e.path().extension() != ".f32") {
      detail::removeAbandonedTemp(e.path(), L".f32", L".tmp");
      continue;
    }
    F f{e.path(), e.file_size(ec), e.last_write_time(ec)};
    total += f.size;
    files.push_back(std::move(f));
  }
  std::sort(files.begin(), files.end(), [](const F& a, const F& b) { return a.t < b.t; });
  for (const F& f : files) {
    if (total <= limit) break;
    if (f.p == keep) continue;
    if (std::filesystem::remove(f.p, ec)) total -= f.size;
  }
}

}  // namespace

struct SamplePool::DiskState {
  struct Local {
    uint32_t gen = 0;
    bool active = false;
    bool committed = false;
    int64_t frontier = 0;
    std::shared_ptr<Source> src;
  };
  std::vector<Local> local;
  std::vector<AlignedBuffer<uint8_t>> staging;
  HANDLE events[kMaxInflight] = {};
  HANDLE timer = nullptr;
  // OP.4: what the last pass found, for the wait after it. Frames buffered ahead of the reader in the emptiest ring
  // of a stream that still has file left to read (INT64_MAX: no such stream).
  int64_t minAhead = INT64_MAX;
};

namespace {

// OP.4: the disk thread's poll periods (ms). The audio thread never signals it (a claim is lock-free: stream.h), so
// while engaged it has to look at the slots by itself; how often depends on what a late look can cost.
//   kFastPollMs    after a wake (engage, wake, prefetch, a render's waitFilled), for kFastWindowMs: the claims that
//                  need their data at once follow such a call (Play, a locate while playing, a preview), within the
//                  audio device's next buffer. Also while a pass had reads to issue or a render waits.
//   kQuietPollMs   otherwise, at most. Every other claim is made ahead of its first read: a clip's voice claims its
//                  stream ClipPlayerConfig::lookaheadSeconds (0.5 s) before the clip, a loop wrap or a slice starts,
//                  and a stream begun at the file's start has the resident head (2.7 s) before it reads the ring.
// A ring left without a read holds at least 3/4 of its capacity (diskPass refills as soon as a read fits); the quiet
// period is also bounded by a quarter of the time the emptiest one lasts at kDrainFramesPerSecond, a rate no reader
// reaches (a 192 kHz file at 4x speed), so a ring cannot run dry between two looks.
constexpr DWORD kFastPollMs = 2;
constexpr DWORD kQuietPollMs = 50;
constexpr ULONGLONG kFastWindowMs = 250;
constexpr int64_t kDrainFramesPerSecond = 768000;

DWORD quietPollMs(int64_t minAhead) noexcept {
  if (minAhead == INT64_MAX) return kQuietPollMs;
  const int64_t ms = minAhead * 1000 / (4 * kDrainFramesPerSecond);
  return static_cast<DWORD>(std::clamp<int64_t>(ms, kFastPollMs, kQuietPollMs));
}

}  // namespace

// ---- PooledSample -----------------------------------------------------------------------------------------------------

PooledSample::~PooledSample() {
  if (pool_) pool_->removeEntry(this);
}

// ---- SamplePool -------------------------------------------------------------------------------------------------------

SamplePool::SamplePool(PoolConfig config) : config_(std::move(config)), streams_(config_.streamSlots, config_.ringFloats) {
  if (config_.decodedCacheDir.empty()) config_.decodedCacheDir = defaultCacheDir();
  budget_ = config_.budget ? config_.budget : std::make_shared<PoolBudget>(config_.budgetBytes);
  {
    std::lock_guard lock(budget_->listMutex_);
    budget_->pools_.push_back(this);
  }
  wakeEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  filledEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
}

SamplePool::~SamplePool() {
  {
    std::unique_lock lock(budget_->listMutex_);
    std::erase(budget_->pools_, this);
    budget_->idle_.wait(lock, [&] { return busy_ == 0; });  // (another pool making room may be looking through this one)
  }
  stopDiskThread();
  if (wakeEvent_) CloseHandle(wakeEvent_);
  if (filledEvent_) CloseHandle(filledEvent_);
}

void SamplePool::removeEntry(PooledSample* s) noexcept {
  std::shared_ptr<Source> dropped;
  {
    std::lock_guard lock(mutex_);
    auto it = entries_.find(s->key_);
    if (it != entries_.end() && it->second.expired()) entries_.erase(it);
    if (s->promotedSource_ != 0) {  // SM.2: a pinned promotion's old source (readers of its streams are gone now)
      std::lock_guard sl(sourcesMutex_);
      sources_.erase(s->promotedSource_);
    }
    if (s->streamSource_) {
      countHeads(-static_cast<int64_t>(s->bytes_));
      --streamedSamples_;
    } else {
      countResident(-static_cast<int64_t>(s->bytes_ + s->mipBytes_ + s->atRateBytes_));
      mipBytes_ -= s->mipBytes_;
      atRateBytes_ -= s->atRateBytes_;
    }
  }
  if (s->streamSource_) {
    std::lock_guard lock(sourcesMutex_);
    auto it = sources_.find(s->streamSource_);
    if (it != sources_.end()) {
      dropped = std::move(it->second);  // the disk thread may still hold it for an in-flight read
      sources_.erase(it);
    }
  }
}

std::shared_ptr<SamplePool::Source> SamplePool::source(uint32_t id) {
  std::lock_guard lock(sourcesMutex_);
  auto it = sources_.find(id);
  return it == sources_.end() ? nullptr : it->second;
}

Result<SampleRef> SamplePool::load(const std::filesystem::path& path) {
  auto decoder = Decoder::open(path);
  if (!decoder) return std::move(decoder).error();
  Decoder& d = **decoder;
  const SampleInfo& info = d.info();
  if (info.channels > kMaxStreamChannels)
    return Error{ErrorCode::Unsupported, detail::pathUtf8(path) + ": more than 8 channels", {}};
  if (info.frames >= (uint64_t{1} << StreamPool::kFrameBits))
    return Error{ErrorCode::Unsupported, detail::pathUtf8(path) + ": too long", {}};
  const std::string key = identityKey(path, info.identity);
  {
    std::lock_guard lock(mutex_);
    auto it = entries_.find(key);
    if (it != entries_.end())
      if (SampleRef existing = it->second.lock()) {
        existing->lastUse_ = nextTick();
        return existing;
      }
  }
  std::unique_ptr<PooledSample> s(new PooledSample);
  s->path_ = path;
  s->key_ = key;
  s->info_ = info;
  if (auto h = contentHash(path)) s->contentHash_ = *h;

  const uint64_t guarded = (info.frames + 2 * kSampleGuardFrames) * info.channels * sizeof(float);
  if (info.decodedBytes() <= config_.residentLimitBytes) {
    if (config_.reclaimer != nullptr && !fits(guarded)) {
      std::lock_guard budget(budget_->mutex_);  // one demotion at a time (concurrent loads would pick the same victim)
      (void)makeRoom(guarded, true);  // no: nothing left to demote, the load goes over the limit
    }
    auto r = allocResidency(info, static_cast<int64_t>(info.frames));
    auto got = decodeInto(d, *r, 0, static_cast<int64_t>(info.frames));
    if (!got) return std::move(got).error();
    r->view.frames = r->view.residentFrames = *got;  // a truncated file plays as far as it decodes
    s->bytes_ = residencyBytes(*r);
    s->owned_ = std::move(r);
  } else {
    if (auto st = makeStreamed(*s, &d, nullptr); !st) return std::move(st).error();
  }
  s->residency_.store(s->owned_.get(), std::memory_order_release);

  std::lock_guard lock(mutex_);
  auto it = entries_.find(key);
  if (it != entries_.end())
    if (SampleRef existing = it->second.lock()) {  // another thread loaded the same file meanwhile
      existing->lastUse_ = nextTick();
      s->pool_ = nullptr;  // never counted: drop it without touching the books
      if (s->streamSource_) {
        std::lock_guard sl(sourcesMutex_);
        sources_.erase(s->streamSource_);
      }
      return existing;
    }
  s->pool_ = this;
  s->lastUse_ = nextTick();
  if (s->streamSource_) {
    countHeads(static_cast<int64_t>(s->bytes_));
    ++streamedSamples_;
  } else {
    countResident(static_cast<int64_t>(s->bytes_));
  }
  SampleRef ref(s.release());
  entries_[key] = ref;
  return ref;
}

void SamplePool::touch(const SampleRef& s) {
  std::lock_guard lock(mutex_);
  s->lastUse_ = nextTick();
}

void SamplePool::markInUse(std::span<const PooledSample* const> samples) {
  std::lock_guard lock(mutex_);
  ++useEpoch_;
  for (const PooledSample* s : samples)
    if (s != nullptr) {
      s->lastUse_ = nextTick();
      s->inUse_ = useEpoch_;
    }
}

bool SamplePool::buildMips(const PooledSample& s, uint32_t levels, bool evict) {
  levels = std::min(levels, dsp::kMaxMipLevels);
  if (levels == 0) return true;
  std::lock_guard budget(budget_->mutex_);  // the residency read below must not be demoted meanwhile
  if (s.pool_ != this || s.streamSource_ != 0) return false;
  const SampleMips* have = s.ownedMips_.get();
  if (have != nullptr && have->levels >= levels) return true;
  if (have != nullptr && config_.reclaimer == nullptr) return false;
  const SampleView& src = s.owned_->view;
  const auto G = static_cast<int64_t>(kSampleGuardFrames);
  int64_t frames[dsp::kMaxMipLevels];
  size_t total = 0;
  for (uint32_t l = 0; l < levels; ++l) {
    const int64_t prev = l == 0 ? src.frames : frames[l - 1];
    frames[l] = (prev + 1) / 2;
    total += static_cast<size_t>(frames[l] + 2 * G) * src.channels;
  }
  const uint64_t bytes = total * sizeof(float);
  const uint64_t more = bytes - std::min(bytes, s.mipBytes_);
  if (evict ? !makeRoom(more, false) : !fits(more)) return false;
  auto m = std::make_unique<SampleMips>();
  m->levels = levels;
  m->storage = AlignedBuffer<float>(total);
  float* at = m->storage.data();
  for (uint32_t l = 0; l < levels; ++l) {
    SampleView& v = m->level[l];
    const SampleView& from = l == 0 ? src : m->level[l - 1];
    v.frames = v.residentFrames = frames[l];
    v.channels = src.channels;
    v.sampleRate = src.sampleRate >> (l + 1);
    // Level 0 is exactly zero outside [0, frames); a level above it holds real values in its guards.
    const int64_t lo = l == 0 ? 0 : -G, hi = l == 0 ? from.frames : from.frames + G;
    for (uint32_t c = 0; c < src.channels; ++c) {
      v.data[c] = at + G;
      dsp::decimate2(from.data[c], lo, hi, at, -G, frames[l] + 2 * G);
      at += frames[l] + 2 * G;
    }
  }
  std::unique_ptr<SampleMips> old = std::move(s.ownedMips_);
  s.ownedMips_ = std::move(m);
  s.mips_.store(s.ownedMips_.get(), std::memory_order_release);
  if (old) config_.reclaimer->retire(old.release());  // the audio thread may still read the old levels this block
  std::lock_guard lock(mutex_);
  countResident(static_cast<int64_t>(bytes) - static_cast<int64_t>(s.mipBytes_));
  mipBytes_ = mipBytes_ - s.mipBytes_ + bytes;
  s.mipBytes_ = bytes;
  ++mipBuilds_;
  return true;
}

bool SamplePool::buildAtRate(const PooledSample& s, uint32_t rate, bool evict) {
  std::lock_guard budget(budget_->mutex_);  // as buildMips
  if (s.pool_ != this || s.streamSource_ != 0 || rate == 0) return false;
  const SampleView& src = s.owned_->view;
  if (src.sampleRate == rate) return true;
  if (src.sampleRate == 0 || src.channels == 0 || src.frames <= 0) return false;
  const SampleAtRate* have = s.ownedAtRate_.get();
  if (have != nullptr && have->view.sampleRate == rate) return true;
  if (have != nullptr && config_.reclaimer == nullptr) return false;
  const auto G = static_cast<int64_t>(kSampleGuardFrames);
  const int64_t frames = (src.frames * static_cast<int64_t>(rate) + src.sampleRate - 1) / src.sampleRate;
  const uint32_t channels = std::min<uint32_t>(src.channels, 2);  // what a clip plays
  const auto stride = static_cast<size_t>(frames + 2 * G);
  const uint64_t bytes = uint64_t{stride} * channels * sizeof(float);
  const uint64_t more = bytes - std::min(bytes, s.atRateBytes_);
  if (evict ? !makeRoom(more, false) : !fits(more)) return false;
  auto r = std::make_unique<SampleAtRate>();
  r->storage = AlignedBuffer<float>(stride * channels);  // zeros: the resampler adds
  r->view.frames = r->view.residentFrames = frames;
  r->view.channels = channels;
  r->view.sampleRate = rate;
  float* to[2] = {r->storage.data() + G, r->storage.data() + (channels - 1) * stride + G};
  for (uint32_t c = 0; c < channels; ++c) r->view.data[c] = to[c];
  // The player's own read (ClipPlayer::read) of each frame's place, so a clip can go over to the copy while it sounds.
  const double k = static_cast<double>(src.sampleRate) / static_cast<double>(rate);  // source frames per frame of the copy
  const dsp::SincTable& tb = dsp::prepareSincTable(dsp::ResampleQuality::High, dsp::sincStretchQ(k));
  const int64_t step = dsp::toFixed(k);
  constexpr int64_t kChunk = 4096;
  std::vector<float> in[2], spare(kChunk);
  for (int64_t m = -G; m < frames + G; m += kChunk) {
    const auto n = static_cast<uint32_t>(std::min(kChunk, frames + G - m));
    const int64_t pos = dsp::toFixed(static_cast<double>(m) * k);
    const dsp::SincReach reach = dsp::sincReach(tb, pos, step, n);
    const int64_t a = std::clamp<int64_t>(reach.first, 0, src.frames), b = std::clamp<int64_t>(reach.last, a, src.frames);
    for (uint32_t c = 0; c < channels; ++c) {  // the sample, zeros around it
      in[c].assign(static_cast<size_t>(reach.last - reach.first), 0.0f);
      if (b > a) std::memcpy(in[c].data() + (a - reach.first), src.data[c] + a, static_cast<size_t>(b - a) * sizeof(float));
    }
    const float* const from[2] = {in[0].data(), in[channels - 1].data()};
    float* const out[2] = {to[0] + m, channels == 2 ? to[1] + m : spare.data()};  // (a mono input goes to both)
    dsp::sincResample(tb, from, channels, pos - reach.first * dsp::kFixedOne, step, n, nullptr, 1.0f, out);
  }
  std::unique_ptr<SampleAtRate> old = std::move(s.ownedAtRate_);
  s.ownedAtRate_ = std::move(r);
  s.atRate_.store(s.ownedAtRate_.get(), std::memory_order_release);
  if (old) config_.reclaimer->retire(old.release());  // the audio thread may still read the old copy this block
  std::lock_guard lock(mutex_);
  countResident(static_cast<int64_t>(bytes) - static_cast<int64_t>(s.atRateBytes_));
  atRateBytes_ = atRateBytes_ - s.atRateBytes_ + bytes;
  s.atRateBytes_ = bytes;
  ++atRateBuilds_;
  return true;
}

// ---- pins (SM.2) ----------------------------------------------------------------------------------------------------

SamplePin::~SamplePin() {
  if (pool_ != nullptr && sample_ != nullptr) pool_->unpin(*sample_);
}

void SamplePool::unpin(const PooledSample& s) noexcept {
  std::lock_guard lock(mutex_);
  if (s.pins_ > 0) --s.pins_;
}

uint32_t SamplePool::pins(const PooledSample& s) const {
  std::lock_guard lock(mutex_);
  return s.pins_;
}

Result<PinRef> SamplePool::pin(const SampleRef& ref, uint32_t mipLevels) {
  if (ref == nullptr || ref->pool_ != this) return Error{ErrorCode::InvalidArgument, "pin: not a sample of this pool", {}};
  PooledSample& s = const_cast<PooledSample&>(*ref);
  const SampleInfo& info = s.info_;
  if (static_cast<double>(info.frames) > kPinMaxSeconds * static_cast<double>(std::max<uint32_t>(info.sampleRate, 1)))
    return Error{ErrorCode::Unsupported,
                 detail::pathUtf8(s.path_) + " is longer than 10 minutes: a sampler plays at most 10 minutes", {}};
  bool streamed = false;
  {
    std::lock_guard budget(budget_->mutex_);  // vs demotions (makeRoom): pinned before any can pick it
    streamed = s.streamSource_ != 0;
    std::lock_guard lock(mutex_);
    ++s.pins_;
  }
  if (streamed)
    if (Status st = makeResident(s, true); !st) {
      std::lock_guard lock(mutex_);
      --s.pins_;
      return std::move(st).error();
    }
  (void)buildMips(s, mipLevels);  // no room in the budget: the pin holds without mips (reads above rate 2 alias)
  auto pin = std::shared_ptr<SamplePin>(new SamplePin);
  pin->sample_ = ref;
  pin->pool_ = this;
  return PinRef(std::move(pin));
}

// Decodes a streamed sample's whole file into a new residency (TB.8: without the lock, other pools load meanwhile).
Status SamplePool::makeResident(PooledSample& s, bool always) {
  if (config_.reclaimer == nullptr) return Error{ErrorCode::Unsupported, "pin: a streamed sample needs the pool's reclaimer", {}};
  const SampleInfo& info = s.info_;
  auto decoder = Decoder::open(s.path_);
  if (!decoder) return std::move(decoder).error();
  if ((*decoder)->info().channels != info.channels || (*decoder)->info().frames != info.frames)
    return Error{ErrorCode::Unsupported, "the sample's file has changed", {}};
  auto r = allocResidency(info, static_cast<int64_t>(info.frames));
  auto got = decodeInto(**decoder, *r, 0, static_cast<int64_t>(info.frames));
  if (!got) return std::move(got).error();
  r->view.frames = r->view.residentFrames = *got;
  std::shared_ptr<Source> dropped;  // (closes its file after the locks)
  std::lock_guard budget(budget_->mutex_);
  if (s.streamSource_ == 0) return Ok{};  // another one was faster
  const uint64_t bytes = residencyBytes(*r);
  if (!always && !roomFor(s, bytes)) return Error{ErrorCode::Unsupported, "no room in the sample memory", {}};
  std::unique_ptr<Residency> retired = std::move(s.owned_);
  s.owned_ = std::move(r);
  s.residency_.store(s.owned_.get(), std::memory_order_release);
  config_.reclaimer->retire(retired.release());  // the audio thread may still read the old head this block
  std::lock_guard lock(mutex_);
  countHeads(-static_cast<int64_t>(s.bytes_));
  --streamedSamples_;
  countResident(static_cast<int64_t>(bytes));
  s.bytes_ = bytes;
  if (s.promotedSource_ != 0) {  // of the time before it was demoted again: nothing plays from that one any more
    std::lock_guard sl(sourcesMutex_);
    if (const auto it = sources_.find(s.promotedSource_); it != sources_.end()) {
      dropped = std::move(it->second);
      sources_.erase(it);
    }
  }
  s.promotedSource_ = s.streamSource_;  // a clip may still stream from it: its source lives until the entry goes
  s.streamSource_ = 0;
  return Ok{};
}

bool SamplePool::roomFor(const PooledSample& s, uint64_t bytes) const noexcept {
  return !behind_.load(std::memory_order_relaxed) && budget_->used() - std::min(s.bytes_, budget_->used()) + bytes <= budget_->limit();
}

bool SamplePool::promote(const PooledSample& s) {
  if (s.pool_ != this) return false;
  {
    std::lock_guard budget(budget_->mutex_);
    if (s.streamSource_ == 0) return true;
    const uint64_t bytes = (s.info_.frames + 2 * kSampleGuardFrames) * s.info_.channels * sizeof(float);
    if (s.info_.decodedBytes() > config_.residentLimitBytes || !roomFor(s, bytes)) return false;
  }
  return makeResident(const_cast<PooledSample&>(s), false).ok();
}

// Head + stream source for `s`. `d` decodes (at its start) when given; else `from` is the sample's current resident
// data (a demotion: no decoding, the cache file is written from memory).
Status SamplePool::makeStreamed(PooledSample& s, Decoder* d, const Residency* from) {
  const SampleInfo& info = s.info_;
  const int64_t frames = from ? from->view.frames : static_cast<int64_t>(info.frames);
  const int64_t head = std::min<int64_t>(config_.headFrames, frames);
  auto r = allocResidency(info, head);
  r->view.frames = frames;
  auto src = std::make_shared<Source>();
  src->channels = info.channels;
  src->frames = frames;
  std::filesystem::path streamPath = s.path_;
  if (info.pcm != PcmEncoding::None) {
    // Uncompressed: stream the file itself; the head comes from the decoder (or the resident copy).
    src->pcm = info.pcm;
    src->bigEndian = info.bigEndian;
    src->dataOffset = info.dataOffset;
    src->blockAlign = info.blockAlign;
    if (from) {
      for (uint32_t c = 0; c < info.channels; ++c)
        std::memcpy(const_cast<float*>(r->view.data[c]), from->view.data[c], static_cast<std::size_t>(head) * sizeof(float));
    } else {
      auto got = decodeInto(*d, *r, 0, head);
      if (!got) return std::move(got).error();
    }
  } else {
    // Compressed: decode once into the cache (or reuse it), filling the head on the way.
    std::error_code ec;
    std::filesystem::create_directories(config_.decodedCacheDir, ec);
    // M5 review H2: the content hash samples three windows, so two files of one size that differ elsewhere (a
    // re-exported CBR MP3, A-law, IMA ADPCM) share it. The key also carries the source's last-write time: an edited
    // or re-exported file has a new one, while copies and moved projects keep theirs (and their cache).
    const std::filesystem::path cache = config_.decodedCacheDir / (hex(s.contentHash_) + "-" + hex(info.identity.size) +
                                                                   "-" + hex(static_cast<uint64_t>(info.identity.mtime)) + ".f32");
    bool reuse = false;
    if (auto f = detail::File::open(cache, detail::File::Access::Random)) {
      CacheHeader h{};
      const uint64_t frameBytes = uint64_t{info.channels} * 4;
      const uint64_t size = f->size();
      // L6: frames bounded before multiplying (a corrupt count cannot wrap the size check).
      if (f->readExact(0, &h, sizeof h) && std::memcmp(h.magic, kCacheMagic, 8) == 0 && h.version == kCacheVersion &&
          h.channels == info.channels && h.sampleRate == info.sampleRate && h.sourceSize == info.identity.size &&
          h.sourceHash == s.contentHash_ && h.sourceMtime == info.identity.mtime && h.frames > 0 &&
          h.frames < (uint64_t{1} << 40) && size >= kCacheHeaderBytes && h.frames <= (size - kCacheHeaderBytes) / frameBytes) {
        reuse = true;
        src->frames = static_cast<int64_t>(h.frames);
        r->view.frames = src->frames;
        r->view.residentFrames = std::min<int64_t>(head, src->frames);
      }
    }
    if (reuse) {
      std::filesystem::last_write_time(cache, std::filesystem::file_time_type::clock::now(), ec);  // LRU
      // The head from the cache file (plain reads).
      auto f = detail::File::open(cache, detail::File::Access::Sequential);
      if (!f) return std::move(f).error();
      const int64_t headRead = r->view.residentFrames;  // L6: never past the cached frames
      std::vector<uint8_t> raw(static_cast<std::size_t>(headRead) * info.channels * 4);
      if (auto st = f->readExact(kCacheHeaderBytes, raw.data(), raw.size()); !st) return st;
      float* ptrs[kMaxStreamChannels];
      for (uint32_t c = 0; c < info.channels; ++c) ptrs[c] = const_cast<float*>(r->view.data[c]);
      pcmToPlanar(PcmEncoding::F32, false, raw.data(), info.channels, static_cast<std::size_t>(headRead), ptrs);
    } else {
      const std::filesystem::path tmp =
          cache.native() + L"." + std::to_wstring(GetCurrentProcessId()) + L"." + std::to_wstring(GetCurrentThreadId()) + L".tmp";
      HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
      if (h == INVALID_HANDLE_VALUE) return detail::ioError(tmp, "cannot create");
      std::vector<uint8_t> header(kCacheHeaderBytes, 0);
      Status st = writeAll(h, header.data(), header.size(), tmp);
      constexpr int64_t kChunk = 1 << 15;
      std::vector<float> planar(static_cast<std::size_t>(kChunk) * info.channels);
      std::vector<float> inter(planar.size());
      int64_t written = 0;
      while (st && written < frames) {
        const int64_t want = std::min(kChunk, frames - written);
        int64_t got = 0;
        if (from) {
          got = want;
          for (uint32_t c = 0; c < info.channels; ++c)
            std::memcpy(planar.data() + c * kChunk, from->view.data[c] + written, static_cast<std::size_t>(want) * 4);
        } else {
          float* ptrs[kMaxStreamChannels];
          for (uint32_t c = 0; c < info.channels; ++c) ptrs[c] = planar.data() + c * kChunk;
          auto r2 = d->read(ptrs, static_cast<uint64_t>(want));
          if (!r2) {
            st = std::move(r2).error();
            break;
          }
          got = static_cast<int64_t>(*r2);
          if (got == 0) break;
        }
        // Head frames go straight into the resident head.
        for (int64_t f = written; f < std::min(written + got, head); ++f)
          for (uint32_t c = 0; c < info.channels; ++c)
            const_cast<float*>(r->view.data[c])[f] = planar[c * kChunk + static_cast<std::size_t>(f - written)];
        for (int64_t f = 0; f < got; ++f)
          for (uint32_t c = 0; c < info.channels; ++c)
            inter[static_cast<std::size_t>(f) * info.channels + c] = planar[c * kChunk + static_cast<std::size_t>(f)];
        st = writeAll(h, inter.data(), static_cast<std::size_t>(got) * info.channels * 4, tmp);
        written += got;
      }
      if (st) {
        CacheHeader ch{};
        std::memcpy(ch.magic, kCacheMagic, 8);
        ch.version = kCacheVersion;
        ch.channels = info.channels;
        ch.sampleRate = info.sampleRate;
        ch.frames = static_cast<uint64_t>(written);
        ch.sourceSize = info.identity.size;
        ch.sourceHash = s.contentHash_;
        ch.sourceMtime = info.identity.mtime;
        LARGE_INTEGER zero{};
        if (!SetFilePointerEx(h, zero, nullptr, FILE_BEGIN)) st = detail::ioError(tmp, "cannot seek");
        if (st) st = writeAll(h, &ch, sizeof ch, tmp);
      }
      CloseHandle(h);
      if (st && !MoveFileExW(tmp.c_str(), cache.c_str(), MOVEFILE_REPLACE_EXISTING)) st = detail::ioError(cache, "cannot rename");
      if (!st) {
        std::filesystem::remove(tmp, ec);
        return st;
      }
      src->frames = written;
      r->view.frames = written;
      r->view.residentFrames = std::min<int64_t>(head, written);
      trimCache(config_.decodedCacheDir, config_.decodedCacheLimitBytes, cache);
    }
    src->pcm = PcmEncoding::F32;
    src->dataOffset = kCacheHeaderBytes;
    src->blockAlign = info.channels * 4;
    streamPath = cache;
  }
  auto file = detail::File::open(streamPath, detail::File::Access::Overlapped);
  if (!file) return std::move(file).error();
  src->file = std::move(*file);
  uint32_t id;
  {
    std::lock_guard lock(sourcesMutex_);
    id = nextSource_++;
    sources_[id] = std::move(src);
  }
  r->view.streamSource = id;
  s.streamSource_ = id;
  s.bytes_ = residencyBytes(*r);
  s.owned_ = std::move(r);
  return Ok{};
}

void SamplePool::countResident(int64_t bytes) noexcept {
  residentBytes_ += static_cast<uint64_t>(bytes);
  budget_->used_.fetch_add(static_cast<uint64_t>(bytes), std::memory_order_relaxed);
}
void SamplePool::countHeads(int64_t bytes) noexcept {
  headBytes_ += static_cast<uint64_t>(bytes);
  budget_->used_.fetch_add(static_cast<uint64_t>(bytes), std::memory_order_relaxed);
}

SamplePool::Reading::Reading(const SamplePool& pool) : reclaimer_(pool.config_.reclaimer) {
  if (reclaimer_ == nullptr) return;  // (then nothing is ever replaced)
  std::optional<EpochReclaimer::ReaderId> id;
  while (!(id = reclaimer_->registerReader())) std::this_thread::sleep_for(std::chrono::milliseconds(1));
  id_ = *id;
}

SamplePool::Reading::~Reading() {
  if (reclaimer_ == nullptr) return;
  reclaimer_->unregisterReader(id_);
  if (reclaimer_->pending() != 0) (void)reclaimer_->collect();  // what waited for this reader alone (a parked project has no other)
}

// Demotes fully resident samples, the least recently used first, until `incoming` more bytes fit: those of the pools
// behind, then (`own`) this pool's that no image reads. Without `own` this pool keeps all (its caller reads one of them).
// False: they do not fit.
bool SamplePool::makeRoom(uint64_t incoming, bool own) {
  if (fits(incoming)) return true;
  struct Use {  // these pools stay until this is through: the last thing here to go
    PoolBudget& b;
    std::vector<SamplePool*> pools;
    explicit Use(PoolBudget& budget) : b(budget) {
      std::lock_guard lock(b.listMutex_);
      pools = b.pools_;
      for (SamplePool* p : pools) ++p->busy_;
    }
    ~Use() {
      {
        std::lock_guard lock(b.listMutex_);
        for (SamplePool* p : pools) --p->busy_;
      }
      b.idle_.notify_all();
    }
  } use(*budget_);
  std::vector<SampleRef> refused;  // a demotion failed (its file is gone, its cache file cannot be written)
  while (!fits(incoming)) {
    SampleRef victim;
    std::vector<SampleRef> alive;  // dropped after the locks: a last reference must not destroy under one
    const auto look = [&](SamplePool& p, bool imageToo) {
      if (p.config_.reclaimer == nullptr) return;
      std::lock_guard lock(p.mutex_);
      for (auto& [k, w] : p.entries_) {
        SampleRef e = w.lock();
        if (!e) continue;
        if (e->streamSource_ == 0 && (imageToo || e->inUse_ != p.useEpoch_) && e->pins_ == 0 &&
            e->owned_->view.frames > p.config_.headFrames &&  // (a head would hold all of it: nothing to gain)
            (!victim || e->lastUse_ < victim->lastUse_) && std::find(refused.begin(), refused.end(), e) == refused.end())
          victim = e;
        alive.push_back(std::move(e));
      }
    };
    for (SamplePool* p : use.pools)
      if (p->behind_.load(std::memory_order_relaxed) && (own || p != this)) look(*p, true);
    if (!victim && own && !behind_.load(std::memory_order_relaxed)) look(*this, false);
    alive.clear();
    if (!victim) return false;
    SamplePool& from = *victim->pool_;
    if (!from.demote(const_cast<PooledSample&>(*victim))) {
      refused.push_back(std::move(victim));
      continue;
    }
    // Nothing else may come by there for a long time to free it (its readers are offline, so it goes now).
    if (&from != this) (void)from.config_.reclaimer->collect();
  }
  return true;
}

bool SamplePool::demote(PooledSample& s) {
  const Residency* old = s.owned_.get();
  const uint64_t oldBytes = s.bytes_;
  PooledSample tmp;  // build the streamed residency on the side
  tmp.path_ = s.path_;
  tmp.info_ = s.info_;
  tmp.contentHash_ = s.contentHash_;
  if (!makeStreamed(tmp, nullptr, old)) return false;  // (its cache file could not be written: as it was)
  std::unique_ptr<Residency> retired = std::move(s.owned_);
  s.owned_ = std::move(tmp.owned_);
  s.streamSource_ = tmp.streamSource_;
  s.residency_.store(s.owned_.get(), std::memory_order_release);
  config_.reclaimer->retire(retired.release());  // the audio thread may still read the old frames this block
  s.mips_.store(nullptr, std::memory_order_release);  // a streamed sample has no mips
  if (s.ownedMips_) config_.reclaimer->retire(s.ownedMips_.release());
  s.atRate_.store(nullptr, std::memory_order_release);  // nor a copy at another rate
  if (s.ownedAtRate_) config_.reclaimer->retire(s.ownedAtRate_.release());
  std::lock_guard lock(mutex_);
  countResident(-static_cast<int64_t>(oldBytes + s.mipBytes_ + s.atRateBytes_));
  mipBytes_ -= s.mipBytes_;
  atRateBytes_ -= s.atRateBytes_;
  s.mipBytes_ = s.atRateBytes_ = 0;
  countHeads(static_cast<int64_t>(tmp.bytes_));
  s.bytes_ = tmp.bytes_;
  ++streamedSamples_;
  ++demotions_;
  return true;
}

// ---- disk thread --------------------------------------------------------------------------------------------------

void SamplePool::startDiskThread() {
  if (diskThread_.joinable()) return;
  stop_.store(false);
  disk_ = std::make_unique<DiskState>();
  disk_->local.resize(streams_.slotCount());
  for (uint32_t i = 0; i < kMaxInflight; ++i) {
    disk_->staging.emplace_back();  // OPT F3: made at its first read (32 of them, 8 MiB a project, most of it never used)
    disk_->events[i] = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  }
  disk_->timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  diskThread_ = std::thread([this] { diskMain(); });
}

void SamplePool::stopDiskThread() {
  if (!diskThread_.joinable()) return;
  stop_.store(true);
  SetEvent(wakeEvent_);
  diskThread_.join();
  for (HANDLE e : disk_->events)
    if (e) CloseHandle(e);
  if (disk_->timer) CloseHandle(disk_->timer);
  disk_.reset();
}

void SamplePool::engage() {
  engaged_.fetch_add(1);
  SetEvent(wakeEvent_);
}
void SamplePool::disengage() { engaged_.fetch_sub(1); }
void SamplePool::wake() { SetEvent(wakeEvent_); }

bool SamplePool::prefetch(const PooledSample& sample, int64_t frame, Direction dir) {
  const SampleView& v = sample.view();
  if (!v.streamed()) return false;
  if (dir == Direction::Forward ? frame >= v.frames : frame <= v.residentFrames) return false;
  const int64_t start = dir == Direction::Forward ? std::max(frame, v.residentFrames) : std::min(frame, v.frames);
  if (!streams_.addPrefetch(v.streamSource, start, dir, v.channels, v.frames)) return false;
  wake();
  return true;
}

void SamplePool::clearPrefetches() { streams_.clearPrefetches(); }

bool SamplePool::waitFilled(StreamId id, int64_t frames, std::chrono::milliseconds timeout) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  waiters_.fetch_add(1);
  bool ok = false;
  for (;;) {
    const int64_t need = std::min(frames, streams_.remaining(id));
    if (streams_.buffered(id) >= need) {
      ok = true;
      break;
    }
    if (std::chrono::steady_clock::now() >= deadline) break;
    SetEvent(wakeEvent_);
    WaitForSingleObject(filledEvent_, 5);
  }
  waiters_.fetch_sub(1);
  return ok;
}

SamplePool::Stats SamplePool::stats() const {
  Stats s;
  {
    std::lock_guard lock(mutex_);
    for (auto& [k, w] : entries_)
      if (!w.expired()) ++s.samples;
    s.streamedSamples = streamedSamples_;
    s.residentBytes = residentBytes_;
    s.mipBytes = mipBytes_;
    s.mipBuilds = mipBuilds_;
    s.atRateBytes = atRateBytes_;
    s.atRateBuilds = atRateBuilds_;
    s.headBytes = headBytes_;
    s.demotions = demotions_;
  }
  s.ringBytesReserved = uint64_t{streams_.slotCount()} * streams_.ringFloats() * sizeof(float);
  s.ringBytesCommitted = committed_.load();
  s.diskWakeups = wakeups_.load();
  s.diskReads = reads_.load();
  s.diskBytesRead = bytesRead_.load();
  s.underruns = streams_.underruns();
  return s;
}

void SamplePool::diskMain() {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
  SetThreadDescription(GetCurrentThread(), L"pqdaw disk");
  bool busy = false;
  ULONGLONG fastUntil = 0;  // OP.4: GetTickCount64 until which an engaged thread polls at kFastPollMs (after a wake)
  while (!stop_.load()) {
    bool woken = true;
    if (busy || engaged_.load() > 0 || waiters_.load() > 0) {
      // OP.4: 2 ms only while that buys something (see kFastPollMs); else the quiet period. It was 2 ms whenever
      // the transport ran: 500 wakeups a second, 0.6 - 1.6 % of a core, also in a project without an audio clip.
      const DWORD ms = busy || waiters_.load() > 0 || GetTickCount64() < fastUntil ? kFastPollMs : quietPollMs(disk_->minAhead);
      LARGE_INTEGER due;
      due.QuadPart = -10000 * static_cast<LONGLONG>(ms);  // relative, in 100 ns units
      SetWaitableTimer(disk_->timer, &due, 0, nullptr, nullptr, FALSE);
      HANDLE both[2] = {wakeEvent_, disk_->timer};
      woken = WaitForMultipleObjects(2, both, FALSE, INFINITE) == WAIT_OBJECT_0;
    } else {
      WaitForSingleObject(wakeEvent_, INFINITE);  // idle: no timeout, no wakeups
    }
    if (woken) fastUntil = GetTickCount64() + kFastWindowMs;
    wakeups_.fetch_add(1, std::memory_order_relaxed);
    if (stop_.load()) break;
    // M5 review M1: poll again only while some stream still had room for a read. A claimed but unengaged stream (a
    // prefetch held after Stop) with a full ring cannot advance: it needs no polling (engage() and new claims wake
    // the thread), so the thread sleeps without a timeout again instead of waking at 500 Hz.
    if (config_.beforeDiskPass != nullptr) config_.beforeDiskPass(config_.diskUser);
    busy = diskPass();
  }
}

bool SamplePool::diskPass() {
  struct Job {
    uint32_t slot;
    uint32_t gen;
    int64_t first;  // frames [first, first + count)
    int64_t count;
    int64_t urgency;
    OVERLAPPED ov;
  };
  std::vector<Job> jobs;  // the disk thread is not realtime: a small vector per pass is fine
  const uint32_t ringBytes = streams_.ringFloats() * sizeof(float);
  disk_->minAhead = INT64_MAX;
  for (uint32_t i = 0; i < streams_.slotCount(); ++i) {
    const StreamPool::Request r = streams_.request(i);
    DiskState::Local& l = disk_->local[i];
    if (!r.active) {
      if (l.active) {
        l.active = false;
        l.src.reset();
      }
      continue;
    }
    if (!l.active || l.gen != r.gen) {  // a new claim of this slot
      l.active = true;
      l.gen = r.gen;
      l.frontier = r.start;
      l.src = source(r.source);
      if (!l.committed) {
        if (VirtualAlloc(streams_.ring(i), ringBytes, MEM_COMMIT, PAGE_READWRITE)) {
          l.committed = true;
          committed_.fetch_add(ringBytes, std::memory_order_relaxed);
        }
      }
      streams_.publishFill(i, r.gen, l.frontier);
    }
    if (!l.src || !l.committed || r.channels != l.src->channels) continue;
    const int64_t consumed = streams_.consumedPosition(i, r.gen);
    if (consumed < 0) continue;
    const int64_t cap = streams_.ringFrames(r.channels);
    const int64_t chunk = kStagingBytes / l.src->blockAlign;
    // Refill as soon as a whole 256 KiB read fits (or a quarter of a small ring): rings stay nearly full.
    const int64_t minRead = std::min(chunk, cap / 4);
    if (r.dir == Direction::Forward) {
      if (consumed > l.frontier) {  // the reader ran past the data (an underrun): skip ahead
        l.frontier = consumed;
        streams_.publishFill(i, r.gen, l.frontier);
      }
      const int64_t end = std::min(r.frames, l.src->frames);
      const int64_t have = l.frontier - consumed;
      if (l.frontier < end) disk_->minAhead = std::min(disk_->minAhead, have);
      if (l.frontier >= end || cap - have < minRead) continue;
      const int64_t n = std::min({chunk, cap - have, end - l.frontier});
      jobs.push_back({i, r.gen, l.frontier, n, have, {}});
    } else {
      if (consumed < l.frontier) {
        l.frontier = consumed;
        streams_.publishFill(i, r.gen, l.frontier);
      }
      const int64_t have = consumed - l.frontier;
      if (l.frontier > 0) disk_->minAhead = std::min(disk_->minAhead, have);
      if (l.frontier <= 0 || cap - have < minRead) continue;
      const int64_t n = std::min({chunk, cap - have, l.frontier});
      jobs.push_back({i, r.gen, l.frontier - n, n, have, {}});
    }
  }
  if (jobs.empty()) return false;
  std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.urgency < b.urgency; });
  if (jobs.size() > kMaxInflight) jobs.resize(kMaxInflight);
  // Issue every read, then complete them in order.
  for (std::size_t j = 0; j < jobs.size(); ++j) {
    Job& job = jobs[j];
    const Source& src = *disk_->local[job.slot].src;
    const uint64_t offset = src.dataOffset + static_cast<uint64_t>(job.first) * src.blockAlign;
    job.ov = {};
    job.ov.Offset = static_cast<DWORD>(offset);
    job.ov.OffsetHigh = static_cast<DWORD>(offset >> 32);
    job.ov.hEvent = disk_->events[j];
    ResetEvent(disk_->events[j]);
    const DWORD bytes = static_cast<DWORD>(job.count * src.blockAlign);
    if (disk_->staging[j].empty()) disk_->staging[j] = AlignedBuffer<uint8_t>(kStagingBytes);
    if (!ReadFile(src.file.handle(), disk_->staging[j].data(), bytes, nullptr, &job.ov) &&
        GetLastError() != ERROR_IO_PENDING)
      job.count = 0;  // read error: the stream stays where it is (underruns show it)
  }
  bool filledAny = false;
  for (std::size_t j = 0; j < jobs.size(); ++j) {
    Job& job = jobs[j];
    DiskState::Local& l = disk_->local[job.slot];
    const Source& src = *l.src;
    DWORD got = 0;
    if (job.count == 0 || !GetOverlappedResult(src.file.handle(), &job.ov, &got, TRUE)) continue;
    reads_.fetch_add(1, std::memory_order_relaxed);
    bytesRead_.fetch_add(got, std::memory_order_relaxed);
    int64_t frames = got / src.blockAlign;
    if (frames <= 0) continue;
    if (frames < job.count && streams_.request(job.slot).dir == Direction::Reverse) {
      frames = 0;  // a short read below the frontier would leave a hole: retry next pass
      continue;
    }
    // Convert into the ring (two runs at the wrap).
    const uint32_t ch = src.channels;
    const int64_t cap = streams_.ringFrames(ch);
    float* ring = streams_.ring(job.slot);
    const uint8_t* raw = disk_->staging[j].data();
    int64_t first = job.first, left = frames;
    while (left > 0) {
      const int64_t at = first % cap;
      const int64_t run = std::min(left, cap - at);
      float* dst[kMaxStreamChannels];
      for (uint32_t c = 0; c < ch; ++c) dst[c] = ring + c * cap + at;
      pcmToPlanar(src.pcm, src.bigEndian, raw, ch, static_cast<std::size_t>(run), dst);
      raw += run * src.blockAlign;
      first += run;
      left -= run;
    }
    // Publish only if the slot still holds the claim this read was for.
    const StreamPool::Request now = streams_.request(job.slot);
    if (!now.active || now.gen != job.gen || l.gen != job.gen) continue;
    l.frontier = now.dir == Direction::Forward ? job.first + frames : job.first;
    streams_.publishFill(job.slot, job.gen, l.frontier);
    filledAny = true;
  }
  if (filledAny && waiters_.load() > 0) SetEvent(filledEvent_);
  return true;
}

}  // namespace pq::media
