// Per-track project runner (T1.x-arch1; topology changes T3.17): pq/engine/project_program.h describes the protocol.
#include "pq/engine/project_program.h"

#include "pq/dsp/convolve.h"
#include "pq/dsp/curve.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

#include "crossfade.h"
#include "pq/core/tap_ring.h"
#include "pq/core/rt_heap.h"
#include "pq/core/time.h"
#include "pq/engine/audio_workers.h"
#include "pq/engine/callback_stats.h"
#include "pq/engine/latency_plan.h"
#include "pq/engine/source_taps.h"

namespace pq::engine {

using detail::crossfade;
using detail::peakAbs;

// PF.4b: built on a compile thread (JIT delivery): on the RT heap, with its tables (pq/core/rt_heap.h).
struct ProjectProgram::Packet : RtHeapObject {
  template <class T>
  using Table = RtTable<T>;
  uint64_t seq = 0;
  uint64_t graphSeq = 0;  // MT.1: the first graph whose edges cover what it reads (it waits in the ring until then)
  Table<std::shared_ptr<const void>> keepAlive{rtHeap()};  // UnitImage::keepAlive (destroyed after the image)
  std::unique_ptr<ProgramImage> image;
  TransferPlan plan;                                      // from the unit's previous packet (empty for the first)
  SwapMode mode = SwapMode::Auto;
  uint32_t fadeFrames = 1;
  Table<float> params{rtHeap()};                          // indexed by io().params
  Table<std::pair<uint32_t, uint32_t>> paramMap{rtHeap()};  // (new slot, previous packet's slot), equal keys
  Table<std::pair<uint32_t, uint32_t>> paramLinks{rtHeap()};  // (slot, project param)
  Table<const float*> inPtrs{rtHeap()};                   // per global in slot: a bus channel or zeros
  Table<uint16_t> inChannel{rtHeap()};                    // T6.2: per global in slot: its bus channel
  Table<const float*> inLive{rtHeap()};                   // T6.2: per global in slot as a compensated block reads it
  Table<DelayLine*> inLine{rtHeap()};                     // T6.2: per global in slot: its delay line (null: none) …
  Table<DelayLine*> storeLine{rtHeap()};                  // … per inStores entry …
  Table<uint32_t> compSlots{rtHeap()};                    // … the global in slots that have one (numCompSlots of them) …
  uint32_t numCompSlots = 0;
  uint64_t lineSeq = 0;                                   // … under the plan with this sequence (0: not mapped yet)
  Table<float*> outPtrs{rtHeap()};                        // per global out slot: a bus channel or null
  Table<float*> fadePtrs{rtHeap()};                       // the same into `scratch` (while this packet fades out)
  AlignedBuffer<float> scratch;
  struct FadeLane {
    float* bus;                                           // written by the new image, faded in place
    const float* old;                                     // the previous packet's scratch for the same channel
  };
  Table<FadeLane> fade{rtHeap()};                         // when this packet replaces the previous one
  std::unique_ptr<VoiceBinding> binding;                  // voice units
  // Idle units (see the header).
  uint32_t idleAfter = 0;                                 // UnitImage::idleAfterBlocks
  Table<TapRing*> signalTaps{rtHeap()};                   // BR.C: UnitImage::signalTaps (zeros while idle)
  uint64_t paramsGen = ~uint64_t{0};                      // the param generation `params` was last brought to (L1)
  uint32_t curveGen = 0;                                  // dsp::CurveSlot::generation() at its last block
  bool paramsMoved = true;                                // since the image's last block a linked param got another value …
  bool paramsLent = false;                                // … or the caller of params() may have written any (AQ.16)
  uint32_t paramsNeeded = 0;                              // 1 + the highest project param it links (M4)
  Table<const BusStore*> inStores{rtHeap()};              // the distinct buses it reads
  Table<uint32_t> clipSlots{rtHeap()};                    // T5.4: the clip slots it reads (io().clipSlots)
  // Silence (T1.x-silence): ProcessContext::inSilent / outSilent and the buses behind them.
  Table<const BusStore*> inStoreOf{rtHeap()};             // per global in slot (null: reads zeros)
  Table<uint8_t> inSilent{rtHeap()}, outSilent{rtHeap()};  // per global in / out slot
  // CP.7: ProcessContext::inClosed; and, while the unit is dormant, per inStores entry whether every slot that reads it is
  // closed: such a bus may sound (a track whose send is down) and the unit stays idle.
  Table<uint8_t> inClosed{rtHeap()}, storeClosed{rtHeap()};
  bool movesIdle = false;                                 // ProgramImage::movesIdle
  Table<BusStore*> outStores{rtHeap()};                   // the distinct buses it produces
  Table<uint32_t> outStoreOf{rtHeap()};                   // per global out slot: index into outStores, or kNone
  Table<uint8_t> outStoreSilent{rtHeap()};                // scratch, per outStores entry
};

// T6.2: delay rings are a whole number of these frames.
constexpr uint32_t kRingGrain = 64;

// T6.2b: one channel's block into a delay ring, inline (a block is a few hundred bytes: the CRT's call and size
// dispatch cost as much as the copy).
static inline void copyBlock(float* d, const float* s, uint32_t n) noexcept {  // RT-safe
  uint32_t i = 0;
  for (; i + 16 <= n; i += 16) {
    const __m256 a = _mm256_loadu_ps(s + i), b = _mm256_loadu_ps(s + i + 8);
    _mm256_storeu_ps(d + i, a);
    _mm256_storeu_ps(d + i + 8, b);
  }
  for (; i < n; ++i) d[i] = s[i];
}

// T6.2: one compensated input of a reader unit (see the header's "Plugin-delay compensation"); T6.2b: or one of its
// clip slots (bus null, `clip` the slot: ProjectConfig::clipIn / clipActive).
// The ring of each channel is `size` frames plus a MIRROR of its first `mirror` (= stride ≥ any block) frames after
// them, kept equal by every write: a tap of up to `mirror` frames is always contiguous, so the reader's image reads it
// in place (outBase) and a steady line costs one copy per channel per block (the push). Only during a delay change's
// fade does the line write a block (`fade`: the crossfade of the two taps).
// T6.2b: what every block touches comes first, on the line's own cache lines (no pointer chase through the bus).
struct alignas(128) ProjectProgram::DelayLine {
  DelayLine(std::shared_ptr<BusStore> b, uint32_t clipSlot, uint16_t w, uint32_t frames, uint32_t stride);
  // Hot (audio thread, every block).
  AlignedBuffer<float> ring;      // width × (size + mirror), zeroed
  const float* src;               // the bus's channel 0 (null: a clip slot's line) …
  const bool* srcSilent;          // … its silence flag …
  uint32_t srcStride;             // … and its channel stride
  uint32_t size;                  // ring frames (≥ the largest tap + one block; a multiple of kRingGrain: as small as the
                                  // delay allows, so the history the readers touch stays in cache)
  uint32_t mirror;                // frames mirrored after the ring (the program's stride)
  uint32_t write = 0;             // ring frame of the next block's frame 0 (< size)
  uint32_t delay = 0, from = 0;   // the tap, and the tap it fades from
  uint32_t copyQuota = 0;         // MT.1: frames of history copySrc gives it this block (planCopies)
  uint32_t fadePos = 0, fadeLen = 0;
  // BR22.N: a tap further back than the history goes reads zeros, then the first frame pushed: in the middle of a sound
  // a hard edge. `wait` frames until the tap gets there, then `rise` frames of fade-in (0: the tap has its history).
  struct Fill {
    uint32_t wait = 0, rise = 0, pos = 0;
  };
  Fill fill, fromFill;            // of `delay`, of `from`
  uint32_t age = 0;               // frames pushed since the ring was empty (saturates at 2^31)
  uint32_t clip;                  // T6.2b: the clip slot (kNoSlot: a bus line)
  uint64_t silentRun = uint64_t{1} << 62;  // trailing frames of the ring known to be zero
  // Where the reader reads channel c of the delayed block (valid after runLine, while not outSilent).
  const float* outBase = nullptr;
  size_t outStride = 0;
  uint16_t width;
  bool active = false;            // false: bypassed (delay 0, no fade): the reader reads the bus; the ring is stale
  bool outSilent = true;          // the last block read only zeros (the reader then reads the program's zeros)
  // M6 review M2: while its history is copied from a smaller line (`copySrc`, over several blocks), that line plays
  // and this one only takes the pushes. The history's oldest-first frame `copyDone` of copySrc's ring from `copyFrom`.
  DelayLine* copySrc = nullptr;
  uint32_t copyFrom = 0, copyDone = 0;
  // Cold.
  std::shared_ptr<BusStore> bus;  // the input bus (kept alive while a plan names the line); null: a clip slot's line
  AlignedBuffer<float> fade;      // width × stride: the crossfaded block while a delay change fades
  DelayLine* prev = nullptr;      // a smaller line this one replaces (immutable): its history is copied (once)
  // Written by the audio thread, read by setCompensation (non-RT): the history is in (prev is no longer read), and
  // the line is active (M6 review M3: a dropped line is carried forward while it still fades).
  std::atomic<bool> copied{false};
  std::atomic<bool> live{false};
  void setActive(bool v) noexcept {  // RT-safe
    active = v;
    live.store(v, std::memory_order_release);
  }
  // The tap `d` of a line with `age` frames of history (`len`: the fade's length). A gap shorter than the fade lies
  // under the crossfade, which is still near the old tap: the rise is no longer than the gap (no audible dip).
  Fill fillOf(uint32_t d, uint32_t len) const noexcept {  // RT-safe
    return d > age ? Fill{d - age, std::min(d - age, len), 0} : Fill{};
  }
  bool sameSource(const DelayLine& o) const noexcept { return bus == o.bus && clip == o.clip; }
  float* chan(uint16_t c) noexcept { return ring.data() + static_cast<size_t>(c) * (size + mirror); }
};

// T6.2: a voice unit's notes, `delay` frames late (preallocated FIFO; time order kept).
struct ProjectProgram::EventDelay {
  explicit EventDelay(uint32_t capacity) : items(capacity), droppedIds(capacity) {}
  struct Item {
    int64_t at;
    NoteEvent e;
  };
  std::vector<Item> items;  // ring
  uint32_t head = 0, count = 0;
  int64_t lastAt = std::numeric_limits<int64_t>::min();
  uint64_t dropped = 0;
  // M6 review L10: the notes whose note-on was dropped (their offs are dropped too, and take no room): a ring.
  std::vector<uint32_t> droppedIds;
  uint32_t numDroppedIds = 0, nextDroppedId = 0;
  void dropOn(uint32_t id) noexcept {  // RT-safe
    const auto cap = static_cast<uint32_t>(droppedIds.size());
    if (numDroppedIds < cap) {
      droppedIds[numDroppedIds++] = id;
    } else {
      droppedIds[nextDroppedId] = id;
      nextDroppedId = (nextDroppedId + 1) % cap;
    }
  }
  bool forgetDropped(uint32_t id) noexcept {  // RT-safe: true when the note's on was dropped
    for (uint32_t k = 0; k < numDroppedIds; ++k)
      if (droppedIds[k] == id) {
        droppedIds[k] = droppedIds[--numDroppedIds];
        nextDroppedId = 0;
        return true;
      }
    return false;
  }
};

struct ProjectProgram::Compensation {
  uint64_t seq = 0;
  uint64_t topoSeq = 0;  // the topology it was made for (the audio thread takes it once it runs that one)
  uint64_t graphSeq = 0;  // MT.1: … and a graph at least this new (its lines' buses are edges of it)
  bool copying = false;   // MT.1, audio thread: a line of it may still copy its history (planCopies)
  struct Line {
    DelayLine* line;
    uint32_t delay;      // its target tap (0: fade out, then bypass)
  };
  struct Entry {
    Unit* unit = nullptr;
    std::vector<Line> lines;     // bus lines and (T6.2b) clip slot lines
    EventDelay* events = nullptr;
    uint32_t eventDelay = 0;
    // T6.2b: with clip lines, the clip table its images read (ProcessContext::clipIn; numClipSlots · 2, refreshed for
    // the unit's slots each block on the audio thread). Empty: no clip line, the images read the program's.
    mutable std::vector<const float*> clipIn;
  };
  std::vector<Entry> entries;
  std::vector<std::shared_ptr<DelayLine>> owned;        // its lines (and the ones they copy their history from)
  std::vector<std::shared_ptr<EventDelay>> ownedEvents;
};

// MX.19: one state reset request (see the header's "State reset").
struct ProjectProgram::Reset {
  uint64_t seq = 0;
  std::vector<uint64_t> keys;        // sorted, unique
  std::vector<uint64_t> downstream;  // sorted, unique: reset too while the unit's output is non-finite
};

struct ProjectProgram::Unit {  // (128-aligned: its ring)
  explicit Unit(uint32_t pending) : ring(pending) {}
  ~Unit();
  // Audio thread, read by every block's runUnit (PF.4b: together, on the unit's first cache line).
  Packet* cur = nullptr;
  Packet* fadeFrom = nullptr;
  std::atomic<Understudy*> understudy{nullptr};  // AF.2 (owned; non-RT writes it, under mutex_)
  Packet* next = nullptr;    // MT.1: popped by the block's preamble, made current by the unit's task
  uint64_t cost = 0;         // MT.1: its task's measured cost (TSC ticks per frame << kCostShift, EWMA; written by the task)
  std::atomic<uint64_t> pubCost{0};  // AF.1: `cost` and its clip slots', as of the last sum (readCosts)
  std::unique_ptr<VoiceEngine> voices;
  // T6.2: its entry in the plan the audio thread runs (valid while compSeq is that plan's sequence).
  const Compensation::Entry* compEntry = nullptr;
  uint64_t compSeq = 0;
  uint32_t fadePos = 0, fadeLen = 0;
  uint32_t quietBlocks = 0;  // consecutive blocks with silent inputs, no voice, no event and unchanged params
  // T6.7 / RT.2: its track inputs (setUnitInputs): slot << 32 | channels << 16 | first, the first `inputs` of them.
  std::atomic<uint32_t> inputs{0};
  std::array<std::atomic<uint64_t>, kMaxUnitInputs> input{};
  bool idle = false;         // skipped last block (its bus channels are zero)
  // T1.x-silence: what its image reported after the last block it ran (ProcessContext::dormant / tailsDone).
  bool dormant = false;
  bool tailsDone = true;
  bool endVoices = false;    // AF.2: its next events begin with an AllSoundOff (evictUnderstudy)
  // Audio thread, colder.
  EventBuffer eventBuf{1};
  UnitStats stats;
  UnitLayout cfg;
  // Non-RT (ProjectProgram::mutex_).
  std::vector<Packet*> inflight;     // published, not yet retired, in sequence order (owned)
  Packet* last = nullptr;
  uint64_t nextSeq = 1;
  bool lanesPrepared = false;
  // Hand-over.
  SpscRing<Packet*> ring;
  std::atomic<uint64_t> retiredThrough{0};
  // MX.19: the reset waiting for the unit's next run (null: none; the audio thread clears it once taken), the sequence
  // of the last one taken (written by the audio thread), the requests not known taken yet (non-RT, owned).
  std::atomic<Reset*> reset{nullptr};
  std::atomic<uint64_t> resetTaken{0};
  std::vector<std::unique_ptr<Reset>> resets;
  uint64_t nextReset = 1;
};

// A bus: `width` planar channels of `stride` floats at fixed addresses for its whole life (shared by every topology
// that keeps the bus).
struct ProjectProgram::BusStore {
  BusStore(uint16_t w, uint32_t s, std::string k, bool m)
      : data(static_cast<size_t>(w) * s), width(w), stride(s), key(std::move(k)), metered(m) {}
  AlignedBuffer<float> data;  // zeroed
  uint16_t width;
  uint32_t stride;
  std::string key;
  bool metered;  // non-RT (readMeters / publishTopology, mutex_); the audio thread reads Topology::metered
  // Meter (audio thread accumulates and publishes; readMeters() reads and asks for a restart through meterGen_).
  uint32_t seenGen = 0;
  float accPeak[2] = {0.0f, 0.0f};
  double accSq[2] = {0.0, 0.0};
  uint64_t accN = 0;
  std::atomic<float> pubPeak[2] = {0.0f, 0.0f};
  std::atomic<float> pubMs[2] = {0.0f, 0.0f};
  std::atomic<uint32_t> pubNonFinite{0};          // SW.B4: BusLevel::nonFinite (the audio thread is its one writer)
  float* channel(uint16_t c) noexcept { return data.data() + static_cast<size_t>(c) * stride; }
  bool silent = false;  // audio thread: its producer is idle and zeroed it (idle units)
  // OP.4, audio thread: the bus was silent in every block of the current meter window so far and zeros are what the
  // meter publishes (peak, mean square): a silent block has nothing to add or publish.
  bool zeroPublished = false;
};

ProjectProgram::DelayLine::DelayLine(std::shared_ptr<BusStore> b, uint32_t clipSlot, uint16_t w, uint32_t frames,
                                     uint32_t stride)
    : ring(static_cast<size_t>(w) * (frames + stride)),
      src(b != nullptr ? b->data.data() : nullptr),
      srcSilent(b != nullptr ? &b->silent : nullptr),
      srcStride(b != nullptr ? b->stride : 0u),
      size(frames),
      mirror(stride),
      clip(clipSlot),
      width(w),
      bus(std::move(b)),
      fade(static_cast<size_t>(w) * stride) {}

// One entry of a topology's run order.
struct ProjectProgram::Slot {
  Unit* unit = nullptr;
  EventSource events;
  std::vector<float*> own;                           // the bus channels the unit produces (audibility peak)
  bool zombie = false;
  std::vector<std::pair<Unit*, uint64_t>> waitFor;  // zombie: (reader, sequence it must make current, then not fade)
  // The metered buses it produces (ProjectLayout::busMetered, fixed when the topology is made: the audio thread never
  // reads BusStore::metered, which a later publishTopology() rewrites, M3 review L12). MT.1: its task meters them.
  std::vector<BusStore*> metered;
  std::vector<BusStore*> ownStores;  // the topology's buses holding `own` (idle units mark them silent)
};

}  // namespace pq::engine
#include "project_understudy.h"
namespace pq::engine {

struct ProjectProgram::Topology {
  uint64_t seq = 0;
  std::vector<Slot> order;
  std::unique_ptr<std::atomic<uint8_t>[]> alive;     // per order entry (zombies die: RT writes, collect reads)
  std::vector<std::shared_ptr<BusStore>> stores;     // per bus of the layout
  std::vector<std::shared_ptr<BusStore>> extra;      // buses only zombies still use
  BusStore* output = nullptr;
  std::vector<std::pair<uint32_t, Packet*>> swaps;   // (order index, packet) made current at the switch
  std::vector<BusStore*> zeroAtSwitch;               // buses whose zombies were dropped
  std::vector<Unit*> evict;                          // AF.2: units whose understudy uses a bus this topology drops
  Graph* graph = nullptr;  // MT.1: its first task graph (owned by graphInflight_), current from the switch
  std::vector<std::pair<BusStore*, uint32_t>> values;  // AP.2b: (bus, bus value index), ProjectLayout::busValue
  std::vector<BusStore*> records;                      // RT.2: per record source, its bus (ProjectLayout::busRecord)
  std::vector<BusStore*> views;                        // VS.1: per source slot, its bus (ProjectLayout::busView)
  // MT.5 (review L6): every store of `stores` and `extra` by the start of its data, sorted (storeIndexOf): a channel's
  // store is a binary search, not a scan of every bus per channel. (start, store, an `extra` store)
  std::vector<std::tuple<const float*, BusStore*, bool>> index;
};

// MT.1: a task graph for one topology (see the header's "Parallel units").
struct ProjectProgram::Graph {
  uint64_t seq = 0, topoSeq = 0;
  bool viaRing = false;  // handed over through graphRing_ (a topology's first graph goes with the topology)
  // [the events task (unless slotEvents)] [clip tasks: clipBase + j renders clip slot clipSlot[j]] [unitBase + k: slot k
  // of the topology's run order]
  TaskGraph tasks;
  uint32_t clipBase = 0, unitBase = 0;
  std::vector<std::vector<const BusStore*>> reads;  // per slot (sorted): what its unit may read (coverage checks)
  std::vector<std::vector<uint32_t>> clipReads;     // MT.6: per slot (sorted): the clip slots its unit may read
  std::vector<uint32_t> clipSlot;                   // MT.6: per clip task, its clip slot
  std::vector<uint32_t> clipOwner;                  // AF.1: ... the first run slot that reads it (its cost is told there)
  std::vector<std::vector<uint32_t>> inlineClips;   // MT.6: per slot, the clip slots its task renders first
  std::vector<uint8_t> clipMask;                    // MT.6: per clip slot (numClipSlots): 1 = the graph renders it
  // Audio thread.
  std::vector<uint64_t> cost;  // rank()'s input
  uint64_t total = 0, critical = 0;  // the last rank's total work and critical path (TSC ticks)
  uint32_t want = 1;                 // the threads it can use (the workers woken for it)
  bool ranked = false;
};

// MT.1: what each thread of a block has for itself.
struct alignas(64) ProjectProgram::WorkerLocal {
  ProcessContext ctx;                     // the unit's context (the block's shared fields refreshed once per block)
  uint64_t stamp = ~uint64_t{0};          // the block ctx was refreshed for
  std::vector<const float*> ownTrackIn;   // workers ≥ 1: their track-input table
  std::vector<const float*>* trackIn = nullptr;
};

namespace {

Error projectError(ErrorCode code, const std::string& m) { return Error{code, "project: " + m, {}}; }

bool meteredBus(const ProjectLayout& l, size_t b) { return !l.busMetered.empty() && l.busMetered[b] != 0; }

// MT.5 (review L6): channel → bus store over ranges sorted by their start (Topology::index and publishTopology's).
template <class Index>
void sortStoreIndex(Index& ix) {
  std::stable_sort(ix.begin(), ix.end(),
                   [](const auto& a, const auto& b) { return std::less<const float*>{}(std::get<0>(a), std::get<0>(b)); });
}
// The position in `ix` of the store holding `ch`, or ix.size().
template <class Index>
size_t storePos(const Index& ix, const float* ch) {
  auto it = std::upper_bound(ix.begin(), ix.end(), ch,
                             [](const float* c, const auto& e) { return std::less<const float*>{}(c, std::get<0>(e)); });
  if (it == ix.begin()) return ix.size();
  --it;
  const auto* st = std::get<1>(*it);
  return std::less<const float*>{}(ch, st->data.data() + st->data.size()) ? static_cast<size_t>(it - ix.begin()) : ix.size();
}


// Peak |x| and Σ x² of n samples (AVX2). RT-safe.
// Returns false when the block held a NaN / ±inf (its float sum of squares is then non-finite: NaN and inf propagate
// through the fmadd lanes, unlike through max; SW.B4).
bool levelOf(const float* x, uint32_t n, float& peak, double& sumSq) noexcept {
  const __m256 absMask = _mm256_castsi256_ps(_mm256_set1_epi32(0x7FFFFFFF));
  __m256 m = _mm256_setzero_ps(), sq = _mm256_setzero_ps();
  uint32_t f = 0;
  for (; f + 8 <= n; f += 8) {
    const __m256 v = _mm256_loadu_ps(x + f);
    m = _mm256_max_ps(m, _mm256_and_ps(v, absMask));
    sq = _mm256_fmadd_ps(v, v, sq);
  }
  // T5.x-perf-audio: the lanes reduced in registers (the max exactly; the 8 partial sums in double, pairwise), not
  // through memory one by one (one call per metered bus channel per block: 128 for 64 tracks).
  __m128 m4 = _mm_max_ps(_mm256_castps256_ps128(m), _mm256_extractf128_ps(m, 1));
  m4 = _mm_max_ps(m4, _mm_movehl_ps(m4, m4));
  m4 = _mm_max_ss(m4, _mm_shuffle_ps(m4, m4, 1));
  float p = _mm_cvtss_f32(m4);
  const __m256d d4 = _mm256_add_pd(_mm256_cvtps_pd(_mm256_castps256_ps128(sq)), _mm256_cvtps_pd(_mm256_extractf128_ps(sq, 1)));
  const __m128d d2 = _mm_add_pd(_mm256_castpd256_pd128(d4), _mm256_extractf128_pd(d4, 1));
  double s = _mm_cvtsd_f64(_mm_add_sd(d2, _mm_unpackhi_pd(d2, d2)));
  for (; f < n; ++f) {
    p = std::max(p, std::fabs(x[f]));
    s += static_cast<double>(x[f]) * x[f];
  }
  peak = std::max(peak, p);
  sumSq += s;
  return s - s == 0.0;
}

Status validateLayout(const ProjectConfig& config, const ProjectLayout& layout) {
  if (layout.units.empty()) return projectError(ErrorCode::InvalidArgument, "no units");
  if (layout.busWidth.size() != layout.busProducer.size())
    return projectError(ErrorCode::InvalidArgument, "busWidth and busProducer differ in size");
  if (!layout.busKey.empty() && layout.busKey.size() != layout.busWidth.size())
    return projectError(ErrorCode::InvalidArgument, "busKey must be empty or have one key per bus");
  for (size_t b = 0; b < layout.busWidth.size(); ++b) {
    if (layout.busWidth[b] == 0) return projectError(ErrorCode::InvalidArgument, "bus " + std::to_string(b) + " has no channels");
    if (layout.busProducer[b] >= layout.units.size())
      return projectError(ErrorCode::InvalidArgument, "bus " + std::to_string(b) + " has no valid producer");
  }
  if (layout.outputBus != kNoBus && layout.outputBus >= layout.busWidth.size())
    return projectError(ErrorCode::InvalidArgument, "the output bus does not exist");
  if (config.numOut > kMaxChannels) return projectError(ErrorCode::InvalidArgument, "too many device channels");
  for (const UnitLayout& u : layout.units)
    if (u.eventSlot != kNoSlot && u.eventSlot >= config.eventSources.size())
      return projectError(ErrorCode::InvalidArgument, "unit '" + u.name + "': event slot out of range");
  return Ok{};
}

}  // namespace

Result<std::unique_ptr<ProjectProgram>> ProjectProgram::create(const ProjectConfig& config, ProjectLayout layout) {
  if (Status st = validateLayout(config, layout); !st.ok()) return st.error();
  // MT.5: the test builds' parallel default (pq/core/parallel_test.h): a program with the ship threshold runs every
  // block on a chaos pool of its own until its owner sets one (an Engine always does).
  ProjectConfig c = config;
  AudioWorkers::Config wc;
  wc.realtime = false;
  const bool test = c.parallelMinMicros == ProjectConfig::kDefaultParallelMinMicros && AudioWorkers::applyTestDefault(wc);
  if (test) c.parallelMinMicros = 0;
  std::unique_ptr<ProjectProgram> p(new ProjectProgram(c, std::move(layout)));
  if (test && wc.threads > 1)
    if (auto w = AudioWorkers::create(wc); w.ok()) {
      p->setWorkers(w.value().get());
      p->ownWorkers_ = std::move(w.value());
    }
  return p;
}

std::unique_ptr<ProjectProgram::Unit> ProjectProgram::makeUnit(const UnitLayout& cfg) {
  auto u = std::make_unique<Unit>(std::bit_ceil(std::max(2u, cfg_.maxPendingPerUnit)));
  u->cfg = cfg;
  if (u->cfg.voices) u->voices = std::make_unique<VoiceEngine>();
  // VP.4: a plain unit with an event slot (an instrument plugin) gets its notes as the block's events.
  if (u->cfg.voices || u->cfg.eventSlot != kNoSlot) u->eventBuf = EventBuffer(std::max(cfg_.eventCapacity, 1u));
  return u;
}

ProjectProgram::ProjectProgram(const ProjectConfig& config, ProjectLayout layout)
    : cfg_(config),
      layout_(std::move(layout)),
      graphRing_(std::bit_ceil(std::max<uint32_t>(64u, 2u * (config.numClipSlots + static_cast<uint32_t>(layout_.units.size())) + 16u))) {
  cfg_.maxBlockFrames = std::max(cfg_.maxBlockFrames, 1u);
  stride_ = (cfg_.maxBlockFrames + 15u) & ~15u;
  zeros_ = AlignedBuffer<float>(stride_);
  trackIn_.assign(2 * static_cast<size_t>(std::max(cfg_.numClipSlots, 1u)), nullptr);  // RT.2
  clipCost_.assign(cfg_.numClipSlots, 0);  // MT.6
  if (cfg_.hook.fn == nullptr) cfg_.slotEvents = false;  // (without a hook an event source may run the timeline)
  {
    auto b = std::make_unique<ParamBlock>();
    b->size = cfg_.numProjectParams;
    b->data = std::make_unique<float[]>(std::max<size_t>(b->size, 1));  // zeros
    params_ = b->data.get();
    numParams_ = b->size;
    reservedParams_ = b->size;
    paramBlocks_.push_back(std::move(b));
  }
  reader_ = *reclaimer_.registerReader();
  silence_ = static_cast<float>(std::pow(10.0, static_cast<double>(cfg_.silenceDb) / 20.0));
  fadeFrames10ms_ = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(0.01 * cfg_.sampleRate)));
  for (size_t b = 0; b < layout_.busWidth.size(); ++b)
    stores_.push_back(std::make_shared<BusStore>(layout_.busWidth[b], stride_,
                                                 layout_.busKey.empty() ? std::string() : layout_.busKey[b],
                                                 meteredBus(layout_, b)));
  auto* t = new Topology;
  t->seq = 0;
  for (uint32_t i = 0; i < layout_.units.size(); ++i) {
    units_.push_back(makeUnit(layout_.units[i]));
    std::vector<float*> own;
    for (uint32_t b = 0; b < layout_.busWidth.size(); ++b)
      if (layout_.busProducer[b] == i)
        for (uint16_t c = 0; c < layout_.busWidth[b]; ++c) own.push_back(stores_[b]->channel(c));
    ownChannels_.push_back(own);
    Slot s;
    s.unit = units_.back().get();
    s.own = std::move(own);
    const UnitLayout& ul = layout_.units[i];
    if (ul.eventSlot != kNoSlot) s.events = cfg_.eventSources[ul.eventSlot];  // VP.4: plain units too
    t->order.push_back(std::move(s));
  }
  t->alive = std::make_unique<std::atomic<uint8_t>[]>(t->order.size());
  for (size_t i = 0; i < t->order.size(); ++i) t->alive[i].store(1, std::memory_order_relaxed);
  t->stores = stores_;
  for (size_t b = 0; b < stores_.size(); ++b)  // (the first topology's run order is the layout's)
    if (meteredBus(layout_, b)) t->order[layout_.busProducer[b]].metered.push_back(stores_[b].get());
  for (size_t b = 0; b < layout_.busValue.size() && b < t->stores.size(); ++b)  // AP.2b
    if (layout_.busValue[b] < kMaxBusValues) t->values.emplace_back(t->stores[b].get(), layout_.busValue[b]);
  recordsOf(*t, layout_);  // RT.2
  viewsOf(*t, layout_);    // VS.1
  ownStoresOf(*t);
  t->output = layout_.outputBus != kNoBus ? stores_[layout_.outputBus].get() : nullptr;
  topoInflight_.push_back(t);
  topo_ = t;
  locals_.push_back(std::make_unique<WorkerLocal>());  // MT.1: worker 0 (the caller of process())
  locals_[0]->trackIn = &trackIn_;
  std::unique_ptr<Graph> g = makeGraph(*t);
  g->seq = nextGraphSeq_++;
  t->graph = graph_ = graphLast_ = g.get();
  graphInflight_.push_back(g.release());
  graphCurrent_.store(graph_->seq, std::memory_order_relaxed);
}

ProjectProgram::~ProjectProgram() {
  delete sourceTaps_.load(std::memory_order_relaxed);
  for (Topology* t : topoInflight_) delete t;
  topoInflight_.clear();
  for (Graph* g : graphInflight_) delete g;
  graphInflight_.clear();
  for (Compensation* c : compInflight_) delete c;
  compInflight_.clear();
  units_.clear();    // each Unit frees its in-flight packets
  zombies_.clear();
  // reclaimer_'s destructor frees the retired packets, units and topologies.
}

Result<std::unique_ptr<ProjectProgram::Packet>> ProjectProgram::makePacket(
    const Unit& U, uint32_t unitIndex, const ProjectLayout& layout, const std::vector<std::shared_ptr<BusStore>>& stores,
    const std::vector<float*>& ownChannels, UnitImage ui, const SwapPolicy& policy, PublishInfo& info) {
  const std::string who = "unit '" + U.cfg.name + "': ";
  if (ui.image == nullptr) return projectError(ErrorCode::InvalidArgument, who + "no image");
  ProgramImage& img = *ui.image;
  const ImageInterface& io = img.io();
  if (io.sampleRate != cfg_.sampleRate || io.maxBlockFrames != cfg_.maxBlockFrames)
    return projectError(ErrorCode::InvalidArgument, who + "the image's sample rate / maxBlockFrames differ from the project's");
  if (ui.in.size() != io.globalIn.size() || ui.out.size() != io.globalOut.size())
    return projectError(ErrorCode::InvalidArgument, who + "bindings do not match the image's slots");
  const auto numBuses = static_cast<uint32_t>(layout.busWidth.size());
  auto badRef = [&](const BusRef& r) { return r.bus >= numBuses || r.channel >= layout.busWidth[r.bus]; };

  auto p = std::make_unique<Packet>();
  p->seq = U.nextSeq;
  p->mode = policy.mode;
  const float fadeMs = std::clamp(std::isfinite(policy.fadeMs) ? policy.fadeMs : 10.0f, kMinFadeMs, kMaxFadeMs);
  p->fadeFrames = std::max<uint32_t>(1, static_cast<uint32_t>(std::lround(fadeMs * 0.001 * cfg_.sampleRate)));
  const float* zeros = zeros_.data();

  for (const BusRef& r : ui.in) {
    p->inChannel.push_back(r.bus == kNoBus ? uint16_t{0} : r.channel);
    if (r.bus == kNoBus) {
      p->inPtrs.push_back(zeros);
      continue;
    }
    if (badRef(r)) return projectError(ErrorCode::InvalidArgument, who + "an input reads a bus channel that does not exist");
    if (layout.busProducer[r.bus] >= unitIndex)
      return projectError(ErrorCode::InvalidArgument, who + "an input reads bus " + std::to_string(r.bus) +
                                                          ", which is not produced by an earlier unit");
    p->inPtrs.push_back(stores[r.bus]->channel(r.channel));
  }
  std::vector<uint8_t> written(ownChannels.size(), 0);
  for (const BusRef& r : ui.out) {
    if (r.bus == kNoBus) {
      p->outPtrs.push_back(nullptr);
      continue;
    }
    if (badRef(r) || layout.busProducer[r.bus] != unitIndex)
      return projectError(ErrorCode::InvalidArgument, who + "an output writes a bus channel the unit does not produce");
    float* ch = stores[r.bus]->channel(r.channel);
    const auto k = static_cast<size_t>(std::find(ownChannels.begin(), ownChannels.end(), ch) - ownChannels.begin());
    if (written[k]) return projectError(ErrorCode::InvalidArgument, who + "two outputs write the same bus channel");
    written[k] = 1;
    p->outPtrs.push_back(ch);
  }
  if (std::find(written.begin(), written.end(), uint8_t{0}) != written.end())
    return projectError(ErrorCode::InvalidArgument, who + "the image leaves a channel of a bus it produces unwritten");
  for (const auto& [slot, param] : ui.paramLinks)
    if (slot >= io.params.size() || param >= reservedParams_)
      return projectError(ErrorCode::InvalidArgument, who + "a param link is out of range");
  for (const auto& [slot, param] : ui.paramLinks) p->paramsNeeded = std::max(p->paramsNeeded, param + 1);
  p->paramLinks.assign(ui.paramLinks.begin(), ui.paramLinks.end());
  p->keepAlive.assign(std::make_move_iterator(ui.keepAlive.begin()), std::make_move_iterator(ui.keepAlive.end()));
  ui.keepAlive.clear();
  p->idleAfter = ui.idleAfterBlocks;
  p->signalTaps.assign(ui.signalTaps.begin(), ui.signalTaps.end());
  for (uint32_t k : io.clipSlots)  // T5.4
    if (k < cfg_.numClipSlots) p->clipSlots.push_back(k);
  for (const BusRef& r : ui.in)
    if (r.bus != kNoBus && std::find(p->inStores.begin(), p->inStores.end(), stores[r.bus].get()) == p->inStores.end())
      p->inStores.push_back(stores[r.bus].get());
  for (const BusRef& r : ui.in) p->inStoreOf.push_back(r.bus != kNoBus ? stores[r.bus].get() : nullptr);
  p->inLive = p->inPtrs;
  p->inLine.assign(p->inPtrs.size(), nullptr);
  p->compSlots.assign(p->inPtrs.size(), 0u);
  p->inSilent.assign(ui.in.size(), 0);
  p->inClosed.assign(ui.in.size(), 0);
  p->storeClosed.assign(p->inStores.size(), 0);
  p->storeLine.assign(p->inStores.size(), nullptr);
  p->outSilent.assign(ui.out.size(), 0);
  for (const BusRef& r : ui.out) {
    if (r.bus == kNoBus) {
      p->outStoreOf.push_back(graph::kNone);
      continue;
    }
    BusStore* b = stores[r.bus].get();
    auto it = std::find(p->outStores.begin(), p->outStores.end(), b);
    if (it == p->outStores.end()) {
      p->outStores.push_back(b);
      it = p->outStores.end() - 1;
    }
    p->outStoreOf.push_back(static_cast<uint32_t>(it - p->outStores.begin()));
  }
  p->outStoreSilent.assign(p->outStores.size(), 0);

  // Crossfade scratch: this packet's own outputs while it fades out later.
  const auto slots = static_cast<uint32_t>(p->outPtrs.size());
  p->scratch = AlignedBuffer<float>(static_cast<size_t>(std::max(slots, 1u)) * stride_);
  p->fadePtrs.assign(slots, nullptr);
  for (uint32_t s = 0; s < slots; ++s)
    if (p->outPtrs[s] != nullptr) p->fadePtrs[s] = p->scratch.data() + static_cast<size_t>(s) * stride_;

  for (const graph::ParamSlot& ps : io.params) p->params.push_back(ps.defaultValue);
  info.sequence = p->seq;
  if (U.last != nullptr) {
    Packet& prev = *U.last;
    ProgramImage& pi = *prev.image;
    std::unordered_map<uint64_t, uint32_t> prevSlot;
    const auto& pp = pi.io().params;
    for (uint32_t i = 0; i < pp.size(); ++i) prevSlot.try_emplace(pp[i].key, i);
    for (uint32_t i = 0; i < io.params.size(); ++i)
      if (const auto it = prevSlot.find(io.params[i].key); it != prevSlot.end()) p->paramMap.emplace_back(i, it->second);
    // VS.49: the params that read another project param than they did (UnitImage::schedule).
    std::vector<uint8_t> anew;
    if (ui.schedule != nullptr) {
      std::vector<uint32_t> now(io.params.size(), graph::kNone), then(pp.size(), graph::kNone);
      for (const auto& [slot, param] : p->paramLinks) now[slot] = param;
      for (const auto& [slot, param] : prev.paramLinks) then[slot] = param;
      std::vector<uint8_t> other(io.params.size(), 0);
      bool any = false;
      for (const auto& [slot, was] : p->paramMap)
        if (now[slot] != then[was]) other[slot] = 1, any = true;
      if (any) anew = statesFollowing(*ui.schedule, other);
    }
    auto plan = buildTransferPlan(pi.stateLayout(), pi.stateArena(), img.stateLayout(), img.stateArena(), anew);
    if (!plan.ok()) return plan.error();
    p->plan = std::move(plan.value());
    info.plan = p->plan;
    info.paramsCarried = static_cast<uint32_t>(p->paramMap.size());
    // Fade lanes: every produced bus channel, from the previous packet's scratch slot for it.
    for (uint32_t s = 0; s < slots; ++s) {
      if (p->outPtrs[s] == nullptr) continue;
      const float* old = nullptr;
      for (size_t t = 0; t < prev.outPtrs.size(); ++t)
        if (prev.outPtrs[t] == p->outPtrs[s]) old = prev.fadePtrs[t];
      p->fade.push_back({p->outPtrs[s], old != nullptr ? old : zeros});
    }
  }
  p->image = std::move(ui.image);
  p->movesIdle = p->image->movesIdle();
  return p;
}

Result<PublishInfo> ProjectProgram::publish(uint32_t unitIndex, UnitImage ui, const SwapPolicy& policy) {
  std::lock_guard lock(mutex_);
  collectLocked();
  if (unitIndex >= units_.size()) return projectError(ErrorCode::InvalidArgument, "no unit " + std::to_string(unitIndex));
  if (ui.image == nullptr) return projectError(ErrorCode::InvalidArgument, "no image");
  if (!topoInflight_.empty() && topoInflight_.back()->seq > topoCurrent_.load(std::memory_order_acquire))
    return projectError(ErrorCode::Overflow, "a topology change is pending; retry after the audio thread has switched");
  Unit& U = *units_[unitIndex];
  const VoiceSlots vs = ui.voiceSlots;
  PublishInfo info;
  auto made = makePacket(U, unitIndex, layout_, stores_, ownChannels_[unitIndex], std::move(ui), policy, info);
  if (!made.ok()) return made.error();
  std::unique_ptr<Packet> p = std::move(made.value());
  if (U.cfg.voices) {
    if (!U.lanesPrepared) {
      if (Status st = U.voices->prepareLanes(p->image->io(), U.cfg.voice); !st.ok()) return st.error();
      U.lanesPrepared = true;
    }
    auto b = U.voices->makeBinding(p->image.get(), vs.doneSlot, vs.monitorMask);
    if (!b.ok()) return b.error();
    p->binding = std::move(b.value());
  }
  Packet* raw = p.get();
  U.inflight.push_back(raw);
  // MT.1: a bus the running graph does not let this unit read needs a new graph first (the packet waits for it).
  if (!coveredLocked(U, std::span<const BusStore* const>(raw->inStores.data(), raw->inStores.size()),
                     std::span<const uint32_t>(raw->clipSlots.data(), raw->clipSlots.size())))
    if (Status st = pushGraphLocked(makeGraph(*topoInflight_.back())); !st.ok()) {
      U.inflight.pop_back();
      return st.error();
    }
  raw->graphSeq = graphLast_->seq;
  if (!U.ring.tryPush(raw)) {
    U.inflight.pop_back();
    return projectError(ErrorCode::Overflow, "unit '" + U.cfg.name + "': too many images pending; retry after the audio thread has taken some");
  }
  p.release();  // owned through inflight (then the reclaimer)
  U.last = raw;
  ++U.nextSeq;
  return info;
}

Result<TopologyInfo> ProjectProgram::publishTopology(ProjectLayout layout, std::vector<TopologyUnit> units) {
  if (Status st = validateLayout(cfg_, layout); !st.ok()) return st.error();
  std::lock_guard lock(mutex_);
  collectLocked();
  if (!topoInflight_.empty() && topoInflight_.back()->seq > topoCurrent_.load(std::memory_order_acquire))
    return projectError(ErrorCode::Overflow, "a topology change is already pending");
  const auto n = static_cast<uint32_t>(layout.units.size());
  if (units.size() != n) return projectError(ErrorCode::InvalidArgument, "topology: one TopologyUnit per layout unit");
  std::vector<uint8_t> taken(units_.size(), 0);
  for (uint32_t i = 0; i < n; ++i) {
    const TopologyUnit& tu = units[i];
    if (tu.from == kNoUnit) {
      if (!tu.hasImage) return projectError(ErrorCode::InvalidArgument, "topology: new unit '" + layout.units[i].name + "' has no image");
      continue;
    }
    if (tu.from >= units_.size() || taken[tu.from])
      return projectError(ErrorCode::InvalidArgument, "topology: unit '" + layout.units[i].name + "' continues an invalid or reused unit");
    taken[tu.from] = 1;
    if (units_[tu.from]->cfg.voices != layout.units[i].voices)
      return projectError(ErrorCode::InvalidArgument, "topology: unit '" + layout.units[i].name + "' changes between voices and none");
  }
  TopologyInfo info;
  // Buses: keep the storage of a bus with the same key and width.
  std::vector<std::shared_ptr<BusStore>> stores;
  std::vector<uint8_t> oldKept(stores_.size(), 0);
  for (size_t b = 0; b < layout.busWidth.size(); ++b) {
    const std::string key = layout.busKey.empty() ? std::string() : layout.busKey[b];
    std::shared_ptr<BusStore> s;
    if (!key.empty())
      for (size_t o = 0; o < stores_.size(); ++o)
        if (!oldKept[o] && stores_[o]->key == key && stores_[o]->width == layout.busWidth[b]) {
          s = stores_[o];
          oldKept[o] = 1;
          break;
        }
    if (s) {
      s->metered = meteredBus(layout, b);  // non-RT (readMeters, under mutex_); the audio thread reads Topology::metered
      ++info.reusedBuses;
    } else {
      s = std::make_shared<BusStore>(layout.busWidth[b], stride_, key, meteredBus(layout, b));
      ++info.newBuses;
    }
    stores.push_back(std::move(s));
  }
  std::vector<std::vector<float*>> own(n);
  for (uint32_t b = 0; b < layout.busWidth.size(); ++b)
    for (uint16_t c = 0; c < layout.busWidth[b]; ++c) own[layout.busProducer[b]].push_back(stores[b]->channel(c));

  // Units: continued or new; packets for the new images (not yet committed to the units).
  std::vector<Unit*> unitPtr(n, nullptr);
  std::vector<std::unique_ptr<Unit>> fresh(n);
  for (uint32_t i = 0; i < n; ++i) {
    if (units[i].from == kNoUnit) {
      fresh[i] = makeUnit(layout.units[i]);
      unitPtr[i] = fresh[i].get();
    } else {
      unitPtr[i] = units_[units[i].from].get();
    }
  }
  std::vector<std::unique_ptr<Packet>> packets(n);
  for (uint32_t i = 0; i < n; ++i) {
    if (!units[i].hasImage) continue;
    Unit& U = *unitPtr[i];
    const VoiceSlots vs = units[i].image.voiceSlots;
    PublishInfo pi;
    auto made = makePacket(U, i, layout, stores, own[i], std::move(units[i].image), units[i].policy, pi);
    if (!made.ok()) return made.error();
    packets[i] = std::move(made.value());
    if (U.cfg.voices) {
      if (!U.lanesPrepared) {
        if (Status st = U.voices->prepareLanes(packets[i]->image->io(), U.cfg.voice); !st.ok()) return st.error();
        U.lanesPrepared = true;
      }
      auto b = U.voices->makeBinding(packets[i]->image.get(), vs.doneSlot, vs.monitorMask);
      if (!b.ok()) return b.error();
      packets[i]->binding = std::move(b.value());
    }
  }

  // Run order: the new units plus the removed ones (zombies), ordered so that every unit runs after whatever writes
  // a bus it reads — both through its new image and through the image it still runs until its swap is over.
  std::vector<uint32_t> zombieOld;
  for (uint32_t o = 0; o < units_.size(); ++o)
    if (!taken[o]) zombieOld.push_back(o);
  const auto z = static_cast<uint32_t>(zombieOld.size());
  const uint32_t total = n + z;
  std::vector<std::tuple<const float*, BusStore*, bool>> storeIx;  // MT.5 (L6): the new stores, then the old ones
  storeIx.reserve(stores.size() + stores_.size());
  for (const auto& s : stores) storeIx.emplace_back(s->data.data(), s.get(), false);
  for (const auto& s : stores_) storeIx.emplace_back(s->data.data(), s.get(), true);
  sortStoreIndex(storeIx);  // (stable: a store in both lists keeps its first entry)
  storeIx.erase(std::unique(storeIx.begin(), storeIx.end(),
                            [](const auto& x, const auto& y) { return std::get<1>(x) == std::get<1>(y); }),
                storeIx.end());
  auto storeOf = [&](const float* ch) -> BusStore* {
    const size_t k = storePos(storeIx, ch);
    return k < storeIx.size() ? std::get<1>(storeIx[k]) : nullptr;
  };
  std::vector<std::unordered_set<const BusStore*>> reads(total), writes(total);
  auto addPacket = [&](uint32_t node, const Packet* p) {
    if (p == nullptr) return;
    for (const float* ch : p->inPtrs)
      if (const BusStore* s = storeOf(ch)) reads[node].insert(s);
    for (const float* ch : p->outPtrs)
      if (ch != nullptr)
        if (const BusStore* s = storeOf(ch)) writes[node].insert(s);
  };
  for (uint32_t i = 0; i < n; ++i) {
    addPacket(i, packets[i].get());
    addPacket(i, unitPtr[i]->last);  // the image that runs until the swap (or keeps running)
    if (const Understudy* us = unitPtr[i]->understudy.load(std::memory_order_relaxed)) addPacket(i, us->unit.last);  // AF.2
    for (float* ch : own[i])
      if (const BusStore* s = storeOf(ch)) writes[i].insert(s);
  }
  for (uint32_t k = 0; k < z; ++k) {
    addPacket(n + k, units_[zombieOld[k]]->last);
    for (float* ch : ownChannels_[zombieOld[k]])
      if (const BusStore* s = storeOf(ch)) writes[n + k].insert(s);
  }
  std::vector<std::vector<uint32_t>> succ(total);
  std::vector<uint32_t> indeg(total, 0);
  for (uint32_t w = 0; w < total; ++w)
    for (uint32_t r = 0; r < total; ++r) {
      if (w == r) continue;
      bool edge = false;
      for (const BusStore* s : writes[w])
        if (reads[r].count(s)) {
          edge = true;
          break;
        }
      if (edge) {
        succ[w].push_back(r);
        ++indeg[r];
      }
    }
  // Kahn: among ready nodes, zombies first (they feed old images), then new units in layout order.
  std::vector<uint32_t> order;
  std::vector<uint8_t> done(total, 0);
  while (order.size() < total) {
    uint32_t pick = kNoUnit;
    for (uint32_t k = 0; k < z && pick == kNoUnit; ++k)
      if (!done[n + k] && indeg[n + k] == 0) pick = n + k;
    for (uint32_t i = 0; i < n && pick == kNoUnit; ++i)
      if (!done[i] && indeg[i] == 0) pick = i;
    if (pick == kNoUnit) break;  // a cycle
    done[pick] = 1;
    order.push_back(pick);
    for (uint32_t s : succ[pick]) --indeg[s];
  }
  auto* t = new Topology;
  std::unique_ptr<Topology> guard(t);
  for (Unit* U : unitPtr)  // AF.2 (its own hold on the buses keeps them alive until then)
    if (const Understudy* us = U->understudy.load(std::memory_order_relaxed))
      for (const BusStore* b : us->slot.ownStores)
        if (std::none_of(stores.begin(), stores.end(), [&](const auto& x) { return x.get() == b; })) {
          t->evict.push_back(U);
          break;
        }
  if (order.size() < total) {  // no feed-forward order with the zombies: drop them
    order.clear();
    for (uint32_t i = 0; i < n; ++i) order.push_back(i);
    info.zombiesDropped = true;
    for (uint32_t k = 0; k < z; ++k)
      for (float* ch : ownChannels_[zombieOld[k]])
        if (BusStore* s = storeOf(ch)) t->zeroAtSwitch.push_back(s);
  }
  std::vector<uint32_t> slotOf(n, kNoUnit);  // layout unit → its order index
  for (uint32_t node : order) {
    Slot s;
    if (node < n) {
      slotOf[node] = static_cast<uint32_t>(t->order.size());
      s.unit = unitPtr[node];
      s.own = own[node];
      const UnitLayout& ul = layout.units[node];
      if (ul.eventSlot != kNoSlot) s.events = cfg_.eventSources[ul.eventSlot];  // VP.4: plain units too
      if (packets[node]) t->swaps.emplace_back(static_cast<uint32_t>(t->order.size()), packets[node].get());
    } else {
      const uint32_t o = zombieOld[node - n];
      Unit& Z = *units_[o];
      s.unit = &Z;
      s.own = ownChannels_[o];
      s.zombie = true;
      const UnitLayout& ul = Z.cfg;
      if (ul.eventSlot != kNoSlot) s.events = cfg_.eventSources[ul.eventSlot];  // VP.4: plain units too
      // Readers of the zombie's buses (through the image they run now) wait for their new image and its fade.
      for (uint32_t r = 0; r < n; ++r) {
        bool reads0 = false;
        if (const Packet* lp = unitPtr[r]->last)
          for (const float* ch : lp->inPtrs)
            for (float* zc : ownChannels_[o]) reads0 |= ch == zc;
        if (reads0 && packets[r]) s.waitFor.emplace_back(unitPtr[r], unitPtr[r]->nextSeq);
      }
      ++info.zombies;
    }
    t->order.push_back(std::move(s));
  }
  t->alive = std::make_unique<std::atomic<uint8_t>[]>(t->order.size());
  for (size_t i = 0; i < t->order.size(); ++i) t->alive[i].store(1, std::memory_order_relaxed);
  t->stores = stores;
  for (size_t b = 0; b < stores.size(); ++b)
    if (meteredBus(layout, b)) t->order[slotOf[layout.busProducer[b]]].metered.push_back(stores[b].get());
  for (size_t b = 0; b < layout.busValue.size() && b < t->stores.size(); ++b)  // AP.2b
    if (layout.busValue[b] < kMaxBusValues) t->values.emplace_back(t->stores[b].get(), layout.busValue[b]);
  if (!info.zombiesDropped)
    for (uint32_t k = 0; k < z; ++k)
      for (float* ch : ownChannels_[zombieOld[k]])
        if (const BusStore* s = storeOf(ch)) {
          bool listed = false;
          for (const auto& x : stores) listed |= x.get() == s;
          for (const auto& x : t->extra) listed |= x.get() == s;
          if (!listed)
            for (const auto& x : stores_)
              if (x.get() == s) t->extra.push_back(x);
        }
  recordsOf(*t, layout);  // RT.2
  viewsOf(*t, layout);    // VS.1
  ownStoresOf(*t);
  t->output = layout.outputBus != kNoBus ? stores[layout.outputBus].get() : nullptr;
  t->seq = nextTopoSeq_;
  // M6 review L7: the running plan, for this topology, without the lines that read a bus no image of their unit reads
  // here (or one whose writers do not all run before it): taken in the same block as the topology, so no line reads a
  // bus outside the run order's edges (PF.5) until the link's plan for this layout arrives. Dropping them is
  // inaudible: nothing reads them. A unit that is gone loses its entry.
  std::unique_ptr<Compensation> pruned;
  if (compLast_ != nullptr && !compLast_->entries.empty() && compInflight_.size() < 6) {
    std::vector<uint32_t> pos(total, kNoUnit);
    for (uint32_t k = 0; k < order.size(); ++k) pos[order[k]] = k;
    pruned = std::make_unique<Compensation>();
    pruned->seq = nextCompSeq_;
    pruned->topoSeq = t->seq;
    auto keep = [&](const void* x) {
      for (const auto& sp : compLast_->owned)
        if (sp.get() == x && std::none_of(pruned->owned.begin(), pruned->owned.end(), [&](const auto& o) { return o.get() == x; }))
          pruned->owned.push_back(sp);
      for (const auto& sp : compLast_->ownedEvents)
        if (sp.get() == x) pruned->ownedEvents.push_back(sp);
    };
    for (const Compensation::Entry& e : compLast_->entries) {
      uint32_t i = 0;
      while (i < n && (units[i].from == kNoUnit || unitPtr[i] != e.unit)) ++i;  // (a continued unit: alive)
      if (i == n || pos[i] == kNoUnit) continue;  // removed
      Compensation::Entry ne;
      ne.unit = e.unit;
      ne.events = e.events;
      ne.eventDelay = e.eventDelay;
      if (!e.clipIn.empty()) ne.clipIn.assign(e.clipIn.size(), nullptr);  // (refreshed every block before it is read)
      if (e.events != nullptr) keep(e.events);
      for (const Compensation::Line& l : e.lines) {
        const BusStore* b = l.line->bus.get();
        bool ok = b == nullptr;  // a clip slot's line reads no bus
        if (!ok && reads[i].count(b) != 0) {
          ok = true;
          for (uint32_t w = 0; w < total && ok; ++w)
            if (writes[w].count(b) != 0 && (pos[w] == kNoUnit || pos[w] >= pos[i])) ok = false;
        }
        if (!ok) continue;
        for (DelayLine* x = l.line; x != nullptr; x = x->copied.load(std::memory_order_acquire) ? nullptr : x->prev) keep(x);
        ne.lines.push_back(l);
      }
      if (!ne.lines.empty() || ne.events != nullptr) pruned->entries.push_back(std::move(ne));
    }
  }

  // Commit (nothing below fails): packets join their units' in-flight lists, units and buses become the published
  // layout, the topology goes to the audio thread.
  for (uint32_t i = 0; i < n; ++i) {
    if (!packets[i]) continue;
    Unit& U = *unitPtr[i];
    Packet* raw = packets[i].release();
    U.inflight.push_back(raw);
    U.last = raw;
    ++U.nextSeq;
    ++info.newImages;
  }
  std::vector<std::unique_ptr<Unit>> next(n);
  for (uint32_t i = 0; i < n; ++i) {
    if (units[i].from == kNoUnit) {
      next[i] = std::move(fresh[i]);
      ++info.newUnits;
    } else {
      next[i] = std::move(units_[units[i].from]);
      next[i]->cfg.name = layout.units[i].name;
      next[i]->cfg.eventSlot = layout.units[i].eventSlot;
      ++info.continued;
    }
  }
  for (uint32_t o : zombieOld) zombies_.emplace_back(t->seq, std::move(units_[o]));
  units_ = std::move(next);
  ownChannels_ = std::move(own);
  stores_ = std::move(stores);
  layout_ = std::move(layout);
  // MT.1: the topology's first graph, from what its slots may read now (the packets above are in flight, and so is the
  // pruned plan's every line): current from the switch, and the pruned plan needs nothing newer.
  {
    std::unique_ptr<Graph> g = makeGraph(*t, pruned.get());
    g->seq = nextGraphSeq_++;
    g->topoSeq = t->seq;
    t->graph = graphLast_ = g.get();
    graphInflight_.push_back(g.release());
    if (pruned) pruned->graphSeq = t->graph->seq;
  }
  if (pruned && compRing_.tryPush(pruned.get())) {  // before the topology: the audio thread takes both in one block
    compInflight_.push_back(pruned.get());
    compLast_ = pruned.release();
    ++nextCompSeq_;
  }
  topoInflight_.push_back(guard.release());
  if (!topoRing_.tryPush(t)) {  // cannot happen: at most one topology is pending
    topoInflight_.pop_back();
    delete t;
    return projectError(ErrorCode::Overflow, "topology ring full");
  }
  info.sequence = nextTopoSeq_++;
  return info;
}

void ProjectProgram::readMeters(std::span<const uint32_t> buses, std::span<BusLevel> out) {
  std::lock_guard lock(mutex_);
  for (size_t i = 0; i < buses.size() && i < out.size(); ++i) {
    BusLevel l;
    const uint32_t b = buses[i];
    if (b < stores_.size() && stores_[b]->metered) {
      BusStore& s = *stores_[b];
      l.channels = static_cast<uint8_t>(std::min<uint16_t>(s.width, 2));
      for (uint32_t c = 0; c < l.channels; ++c) {
        l.peak[c] = s.pubPeak[c].load(std::memory_order_relaxed);
        l.meanSquare[c] = s.pubMs[c].load(std::memory_order_relaxed);
      }
      l.nonFinite = s.pubNonFinite.load(std::memory_order_relaxed);
    }
    out[i] = l;
  }
  meterGen_.fetch_add(1, std::memory_order_release);
}

void ProjectProgram::readNonFinite(std::span<const uint32_t> buses, std::span<BusLevel> out) const {
  std::lock_guard lock(mutex_);
  for (size_t i = 0; i < buses.size() && i < out.size(); ++i) {
    BusLevel l;
    const uint32_t b = buses[i];
    if (b < stores_.size() && stores_[b]->metered) {
      const BusStore& s = *stores_[b];
      l.channels = static_cast<uint8_t>(std::min<uint16_t>(s.width, 2));
      l.nonFinite = s.pubNonFinite.load(std::memory_order_relaxed);
    }
    out[i] = l;
  }
}

// RT-safe (audio thread, inside process() before the reclaimer hears that this reader is quiescent: after that, a
// concurrent collect() may free the units a dead slot of the current topology still names, M3 review C1). Dead
// zombie slots (alive == 0) are skipped: their units are retired, possibly already freed.
bool ProjectProgram::computeQuiet() const noexcept {
  if (topoPending_ != nullptr || !topoRing_.emptyApprox()) return false;
  const Topology& t = *topo_;
  for (size_t i = 0; i < t.order.size(); ++i) {
    if (t.alive[i].load(std::memory_order_relaxed) == 0) continue;
    const Unit& U = *t.order[i].unit;
    if (U.fadeFrom != nullptr || !U.ring.emptyApprox()) return false;
    if (const Understudy* us = U.understudy.load(std::memory_order_acquire); us != nullptr && us->phase != SleepPhase::Live) {  // AF.2
      if (us->phase != SleepPhase::Listening && (us->phase != SleepPhase::Asleep || !us->unit.tailsDone)) return false;
      if (us->phase == SleepPhase::Asleep) continue;
    }
    if (U.voices && U.voices->liveVoices() > 0) return false;
    if (!U.tailsDone) return false;  // T1.x-silence: a reverb or delay tail is still ringing out
  }
  if (comp_ != nullptr)  // T6.2: audio or notes still held in a delay
    for (const Compensation::Entry& e : comp_->entries) {
      for (const Compensation::Line& l : e.lines)
        if (l.line->copySrc != nullptr ||
            (l.line->active && (l.line->fadeLen != 0 || l.line->silentRun < static_cast<uint64_t>(l.line->delay) + lastFrames_)))
          return false;
      if (e.events != nullptr && e.events->count > 0) return false;
    }
  return true;
}

void ProjectProgram::reserveProjectParams(uint32_t count) {
  std::lock_guard lock(mutex_);
  if (count <= reservedParams_) return;
  auto b = std::make_unique<ParamBlock>();
  b->size = count;
  b->data = std::make_unique<float[]>(count);  // zeros; the current values are copied over when it is adopted
  ParamBlock* raw = b.get();
  paramBlocks_.push_back(std::move(b));
  reservedParams_ = count;
  // A block reserved earlier and not taken yet is superseded (it stays owned by paramBlocks_ until destruction).
  pendingParams_.exchange(raw, std::memory_order_acq_rel);
}

uint32_t ProjectProgram::projectParamCapacity() const {
  std::lock_guard lock(mutex_);
  return reservedParams_;
}

void ProjectProgram::adoptProjectParams() noexcept {  // RT-safe
  ParamBlock* b = pendingParams_.exchange(nullptr, std::memory_order_acq_rel);
  if (b == nullptr || b->size <= numParams_) return;
  std::memcpy(b->data.get(), params_, sizeof(float) * numParams_);
  params_ = b->data.get();
  numParams_ = b->size;
  ++paramGen_;
}

bool ProjectProgram::canPublish(uint32_t unit) const {
  std::lock_guard lock(mutex_);
  if (!topoInflight_.empty() && topoInflight_.back()->seq > topoCurrent_.load(std::memory_order_acquire)) return false;
  if (unit >= units_.size()) return true;  // publish() reports the bad index
  const Unit& U = *units_[unit];
  return U.ring.sizeApprox() + 1 < std::bit_ceil(std::max(2u, cfg_.maxPendingPerUnit));
}

uint32_t ProjectProgram::queued(uint32_t unit) const {
  std::lock_guard lock(mutex_);
  return unit < units_.size() ? static_cast<uint32_t>(units_[unit]->ring.sizeApprox()) : 0u;
}

bool ProjectProgram::topologyPending() const {
  std::lock_guard lock(mutex_);
  return !topoInflight_.empty() && topoInflight_.back()->seq > topoCurrent_.load(std::memory_order_acquire);
}

void ProjectProgram::setUnitInputs(std::span<const std::vector<UnitInput>> perUnit) {  // non-RT
  std::lock_guard lock(mutex_);
  for (size_t u = 0; u < units_.size(); ++u) {
    Unit& U = *units_[u];
    uint32_t n = 0;
    if (u < perUnit.size())
      for (const UnitInput& in : perUnit[u]) {
        if (in.channels == 0 || in.slot >= trackIn_.size() / 2 || n == kMaxUnitInputs) continue;
        const uint64_t word = uint64_t{in.first} | uint64_t{std::min<uint8_t>(in.channels, 2)} << 16 | uint64_t{in.slot} << 32;
        U.input[n++].store(word, std::memory_order_relaxed);
      }
    for (uint32_t k = n; k < kMaxUnitInputs; ++k) U.input[k].store(0, std::memory_order_relaxed);
    U.inputs.store(n, std::memory_order_relaxed);
  }
}

void ProjectProgram::clearTrackIn(const Unit& U, std::vector<const float*>& trackIn) noexcept {  // RT-safe
  const uint32_t inputs = U.inputs.load(std::memory_order_relaxed);
  for (uint32_t k = 0; k < inputs && k < kMaxUnitInputs; ++k) {
    const auto slot = static_cast<size_t>(U.input[k].load(std::memory_order_relaxed) >> 32);
    if (2 * slot + 1 < trackIn.size()) trackIn[2 * slot] = trackIn[2 * slot + 1] = nullptr;
  }
}

bool ProjectProgram::readsLocked(const Unit& U, const BusStore* bus) const {
  if (bus == nullptr) return true;
  for (const Packet* p : U.inflight)
    if (std::find(p->inStores.begin(), p->inStores.end(), bus) != p->inStores.end()) return true;
  return false;
}

// MT.1: what each slot of `t` may read and write, and the edges that order them (see the header's "Parallel units").
std::unique_ptr<ProjectProgram::Graph> ProjectProgram::makeGraph(const Topology& t, const Compensation* extra) const {
  auto g = std::make_unique<Graph>();
  const auto S = static_cast<uint32_t>(t.order.size());
  const bool clipTasks = cfg_.clipTasks.slot != nullptr && cfg_.numClipSlots != 0;
  g->topoSeq = t.seq;
  g->reads.resize(S);
  g->clipReads.resize(S);
  const size_t B = t.index.size();  // MT.5 (L6): buses by their position in the topology's index
  auto posOf = [&](const float* ch) { return storePos(t.index, ch); };
  auto linesOf = [&](const Compensation& c, const Unit* u, std::vector<const BusStore*>& out, std::vector<uint32_t>& clips) {
    for (const Compensation::Entry& e : c.entries)
      if (e.unit == u)
        for (const Compensation::Line& l : e.lines) {
          if (l.line->bus != nullptr) out.push_back(l.line->bus.get());  // (a line it copies from: the same bus)
          else clips.push_back(l.line->clip);                             // T6.2b: a clip slot's line (MT.6)
        }
  };
  // Every bus: its accessors in run order (slot, writes).
  std::vector<std::vector<std::pair<uint32_t, bool>>> access(B);
  for (uint32_t k = 0; k < S; ++k) {
    // MT.6: a dead zombie's unit may be freed already (collectLocked, under this mutex): it reads and writes nothing
    // (its task returns at once), and a graph built after it died (a publish's coverage) must not touch it.
    if (t.alive[k].load(std::memory_order_acquire) == 0) continue;
    const Unit& U = *t.order[k].unit;
    std::vector<const BusStore*>& r = g->reads[k];
    std::vector<uint32_t>& cr = g->clipReads[k];
    auto readsOf = [&](const Packet* p) {
      r.insert(r.end(), p->inStores.begin(), p->inStores.end());
      cr.insert(cr.end(), p->clipSlots.begin(), p->clipSlots.end());
    };
    for (const Packet* p : U.inflight) readsOf(p);
    if (const Understudy* us = U.understudy.load(std::memory_order_acquire)) readsOf(us->unit.last);  // AF.2
    for (const Compensation* c : compInflight_) linesOf(*c, &U, r, cr);
    if (compLast_ != nullptr) linesOf(*compLast_, &U, r, cr);
    if (extra != nullptr) linesOf(*extra, &U, r, cr);
    std::sort(r.begin(), r.end());
    r.erase(std::unique(r.begin(), r.end()), r.end());
    std::erase_if(cr, [&](uint32_t c) { return c >= cfg_.numClipSlots; });
    std::sort(cr.begin(), cr.end());
    cr.erase(std::unique(cr.begin(), cr.end()), cr.end());
    std::vector<size_t> w;
    for (const float* ch : t.order[k].own)
      if (const size_t b = posOf(ch); b < B) w.push_back(b);
    std::sort(w.begin(), w.end());
    w.erase(std::unique(w.begin(), w.end()), w.end());
    for (const size_t b : w) access[b].emplace_back(k, true);
    for (const BusStore* rb : r)
      if (const size_t b = posOf(rb->data.data()); b < B && !std::binary_search(w.begin(), w.end(), b))
        access[b].emplace_back(k, false);
  }
  // Unit-to-unit edges (slot indices; offset below): buses, and (slotEvents) units sharing an event source.
  std::vector<std::pair<uint32_t, uint32_t>> unitEdges;
  for (const auto& list : access)
    for (const auto& [w, writes] : list) {
      if (!writes) continue;
      for (const auto& [x, xw] : list)  // the writer against every other accessor, in run order
        if (x != w) unitEdges.emplace_back(std::min(w, x), std::max(w, x));
    }
  if (cfg_.slotEvents) {
    // MT.6 (Q318): each unit gathers its own events; units whose event sources share a `user` (one slot's source,
    // e.g. a zombie and its successor) gather in run order, as the events task did.
    std::vector<std::pair<const void*, uint32_t>> users;
    for (uint32_t k = 0; k < S; ++k)
      if (t.order[k].events.fn != nullptr && t.alive[k].load(std::memory_order_acquire) != 0)
        users.emplace_back(t.order[k].events.user, k);
    std::sort(users.begin(), users.end());
    for (size_t i = 1; i < users.size(); ++i)
      if (users[i].first == users[i - 1].first) unitEdges.emplace_back(users[i - 1].second, users[i].second);
  }
  // MT.6: who renders each clip slot some unit reads. Its only reader, when that unit waits for no other task (an audio
  // track): at the start of its own task (Graph::inlineClips: no task, no edge, the slot's output hot in its cache);
  // otherwise a task of its own, before every reader.
  g->clipMask.assign(clipTasks ? cfg_.numClipSlots : 0u, 0);
  g->inlineClips.resize(S);
  if (clipTasks) {
    std::vector<uint32_t> readers(cfg_.numClipSlots, 0), reader(cfg_.numClipSlots, 0);
    for (uint32_t k = 0; k < S; ++k)
      for (const uint32_t c : g->clipReads[k]) {
        ++readers[c];
        reader[c] = k;
      }
    std::vector<uint8_t> waits(S, 0);
    for (const auto& [from, to] : unitEdges) waits[to] = 1;
    if (!cfg_.slotEvents)
      for (uint32_t k = 0; k < S; ++k) waits[k] |= t.order[k].events.fn != nullptr || cfg_.hook.fn == nullptr ? 1u : 0u;
    for (uint32_t c = 0; c < cfg_.numClipSlots; ++c) {
      if (readers[c] == 0) continue;
      g->clipMask[c] = 1;
      if (readers[c] == 1 && waits[reader[c]] == 0) g->inlineClips[reader[c]].push_back(c);
      else {
        g->clipSlot.push_back(c);
        const auto reads = [c](const std::vector<uint32_t>& r) { return std::binary_search(r.begin(), r.end(), c); };
        g->clipOwner.push_back(static_cast<uint32_t>(std::find_if(g->clipReads.begin(), g->clipReads.end(), reads) - g->clipReads.begin()));
      }
    }
  }
  const auto C = static_cast<uint32_t>(g->clipSlot.size());
  g->clipBase = cfg_.slotEvents ? 0u : 1u;
  g->unitBase = g->clipBase + C;
  const uint32_t U0 = g->unitBase;
  std::vector<std::pair<uint32_t, uint32_t>> edges;
  edges.reserve(unitEdges.size() + S);
  for (const auto& [from, to] : unitEdges) edges.emplace_back(U0 + from, U0 + to);
  for (uint32_t k = 0; k < S; ++k)  // a clip slot's task before every unit reading it
    for (const uint32_t c : g->clipReads[k])
      if (const auto it = std::lower_bound(g->clipSlot.begin(), g->clipSlot.end(), c); it != g->clipSlot.end() && *it == c)
        edges.emplace_back(g->clipBase + static_cast<uint32_t>(it - g->clipSlot.begin()), U0 + k);
  if (!cfg_.slotEvents)
    for (uint32_t k = 0; k < S; ++k)  // the events task: before the units it feeds (every unit without a hook)
      if (t.order[k].events.fn != nullptr || cfg_.hook.fn == nullptr) edges.emplace_back(0, U0 + k);
  g->tasks = TaskGraph::build(U0 + S, std::move(edges));
  g->cost.assign(static_cast<size_t>(U0) + S, 0);
  return g;
}

bool ProjectProgram::coveredLocked(const Unit& U, std::span<const BusStore* const> reads, std::span<const uint32_t> clips) const {
  const Graph* g = graphLast_;
  const Topology* t = topoInflight_.empty() ? nullptr : topoInflight_.back();
  if (g == nullptr || t == nullptr || g->topoSeq != t->seq) return false;
  for (size_t k = 0; k < t->order.size(); ++k) {
    if (t->order[k].unit != &U) continue;
    const std::vector<const BusStore*>& r = g->reads[k];
    for (const BusStore* b : reads)
      if (!std::binary_search(r.begin(), r.end(), b)) return false;
    if (cfg_.clipTasks.slot != nullptr) {  // MT.6: and every clip slot it reads has a task with an edge to it
      const std::vector<uint32_t>& cr = g->clipReads[k];
      for (const uint32_t c : clips)
        if (c < cfg_.numClipSlots && !std::binary_search(cr.begin(), cr.end(), c)) return false;
    }
    return true;
  }
  return false;
}

Status ProjectProgram::pushGraphLocked(std::unique_ptr<Graph> g) {
  g->seq = nextGraphSeq_;
  g->viaRing = true;
  if (!graphRing_.tryPush(g.get()))
    return projectError(ErrorCode::Overflow, "too many task graphs pending; retry after the audio thread has taken some");
  ++nextGraphSeq_;
  graphLast_ = g.get();
  graphInflight_.push_back(g.release());
  return Ok{};
}

void ProjectProgram::setWorkers(AudioWorkers* workers, bool deadline) {  // non-RT, the audio thread not running
  std::lock_guard lock(mutex_);
  if (cfg_.clipTasks.threads != nullptr)  // MT.6: the clip tasks' scratch, per thread
    cfg_.clipTasks.threads(cfg_.clipTasks.user, workers != nullptr ? workers->threads() : 1u);
  if (workers == workers_ && deadline == deadline_) return;  // MT.5 (L3): the same pool keeps its gate state
  deadline_ = deadline;
  if (ownWorkers_ && workers != ownWorkers_.get()) ownWorkers_.reset();  // (its owner took over)
  workers_ = workers;
  const uint32_t n = workers != nullptr ? workers->threads() : 1u;
  while (locals_.size() < n) {
    auto l = std::make_unique<WorkerLocal>();
    l->ownTrackIn.assign(trackIn_.size(), nullptr);
    l->trackIn = &l->ownTrackIn;
    locals_.push_back(std::move(l));
  }
  parallelMinTicks_ = workers != nullptr ? static_cast<uint64_t>(cfg_.parallelMinMicros * 1e-6 * tscFrequencyHz()) : 0u;
  ticksPerFrame_ = tscFrequencyHz() / cfg_.sampleRate;
  rankIn_ = 0;
  parallel_ = gate_ = measureNow_ = false;
  trial_.reset();
}

uint32_t ProjectProgram::numTasks() const noexcept { return graph_ != nullptr ? graph_->tasks.numTasks : 0u; }

Status ProjectProgram::setCompensation(const CompensationPlan& plan) {
  std::lock_guard lock(mutex_);
  collectLocked();
  const auto numUnits = static_cast<uint32_t>(units_.size());
  if (plan.delays.size() != numUnits || plan.unitLatency.size() != numUnits || plan.clipDelays.size() != numUnits ||
      plan.eventDelay.size() != numUnits)
    return projectError(ErrorCode::InvalidArgument, "compensation: the plan is not for the published layout");
  for (uint32_t u = 0; u < numUnits; ++u)
    for (const SourceDelay& d : plan.clipDelays[u])
      if (d.frames > (1u << 26)) return projectError(ErrorCode::InvalidArgument, "compensation: a delay above 2^26 frames");
  for (uint32_t u = 0; u < numUnits; ++u)
    for (const InputDelay& d : plan.delays[u]) {
      if (d.bus >= stores_.size() || layout_.busProducer[d.bus] >= u)
        return projectError(ErrorCode::InvalidArgument, "compensation: unit " + std::to_string(u) + " delays a bus it cannot read");
      if (d.frames > (1u << 26))
        return projectError(ErrorCode::InvalidArgument, "compensation: a delay above 2^26 frames");
    }
  outputLatency_.store(plan.total, std::memory_order_release);
  if (compInflight_.size() >= 6) return projectError(ErrorCode::Overflow, "compensation: too many plans pending");
  auto c = std::make_unique<Compensation>();
  c->seq = nextCompSeq_;
  c->topoSeq = nextTopoSeq_ - 1;  // the last published topology
  const Compensation* last = compLast_;
  for (uint32_t u = 0; u < numUnits; ++u) {
    Unit* U = units_[u].get();
    const Compensation::Entry* prev = nullptr;
    if (last != nullptr)
      for (const Compensation::Entry& e : last->entries)
        if (e.unit == U) prev = &e;
    Compensation::Entry e;
    e.unit = U;
    auto prevLine = [&](const BusStore* b, uint32_t clip) -> const Compensation::Line* {
      if (prev != nullptr)
        for (const Compensation::Line& l : prev->lines)
          if (l.line->bus.get() == b && l.line->clip == clip) return &l;
      return nullptr;
    };
    // A line the plan names, and (M6 review M2) the lines it still copies its history from.
    auto keep = [&](DelayLine* l) {
      for (DelayLine* x = l; x != nullptr; x = x->copied.load(std::memory_order_acquire) ? nullptr : x->prev)
        for (const auto& sp : last->owned)
          if (sp.get() == x && std::none_of(c->owned.begin(), c->owned.end(), [&](const auto& o) { return o.get() == x; }))
            c->owned.push_back(sp);
    };
    // A bus (store) or a clip slot (null store) delayed by `delay`.
    auto addLine = [&](const std::shared_ptr<BusStore>& store, uint32_t clip, uint16_t width, uint32_t delay) {
      // M6 review L7: no line on a bus no image of the unit reads (nothing would read the line; it would read a bus
      // outside the unit's edges — what the parallel units of PF.5 / MT.1 must never do). A clip line reads no bus.
      if (!readsLocked(*U, store.get())) return;
      const Compensation::Line* pl = prevLine(store.get(), clip);
      const uint32_t need = delay + stride_;
      if (pl != nullptr && pl->line->size >= need) {  // the same line: its history and taps carry over
        keep(pl->line);
        e.lines.push_back({pl->line, delay});
        return;
      }
      // A new line (or a larger one copying the old one's history at the switch). M6 review M2: a line that grows
      // grows by half at least, so a Track Delay drag copies its history a few times, not at every step.
      const uint32_t grown = pl != nullptr ? std::max(pl->delay + stride_, pl->line->size + pl->line->size / 2) : 0u;
      const uint32_t frames = (std::max(need, grown) + kRingGrain - 1) / kRingGrain * kRingGrain;
      auto line = std::make_shared<DelayLine>(store, clip, width, frames, stride_);
      if (pl != nullptr) {
        line->prev = pl->line;
        keep(pl->line);
      }
      e.lines.push_back({line.get(), delay});
      c->owned.push_back(std::move(line));
    };
    for (const InputDelay& d : plan.delays[u]) addLine(stores_[d.bus], kNoSlot, stores_[d.bus]->width, d.frames);
    // T6.2b: its clip slots (a program without clip players has nothing to delay).
    if (cfg_.clipIn != nullptr && cfg_.clipActive != nullptr)
      for (const SourceDelay& d : plan.clipDelays[u])
        if (d.slot < cfg_.numClipSlots) addLine(nullptr, d.slot, static_cast<uint16_t>(kClipChannels), d.frames);
    // A line the plan drops fades to 0 first (then it is bypassed, and a later plan forgets it). M6 review M3: also a
    // line an earlier plan dropped while it still fades (or has not started to), so a second plan within the fade
    // (a Track Delay drag) does not jump to the bus. M6 review L7: only while an image of the unit reads its bus (a
    // line never reads a bus its unit does not: no edge PF.5 would not see).
    if (prev != nullptr)
      for (const Compensation::Line& l : prev->lines)
        if ((l.delay != 0 || l.line->live.load(std::memory_order_acquire)) && readsLocked(*U, l.line->bus.get()) &&
            std::none_of(e.lines.begin(), e.lines.end(), [&](const Compensation::Line& x) { return x.line->sameSource(*l.line); })) {
          keep(l.line);
          e.lines.push_back({l.line, 0u});
        }
    if (std::any_of(e.lines.begin(), e.lines.end(), [](const Compensation::Line& l) { return l.line->bus == nullptr; }))
      e.clipIn.assign(static_cast<size_t>(cfg_.numClipSlots) * kClipChannels, nullptr);
    // A unit's event delay stays once made (events it holds must still come out, note-offs above all).
    if ((U->cfg.voices || U->cfg.eventSlot != kNoSlot) && (plan.eventDelay[u] > 0 || (prev != nullptr && prev->events != nullptr))) {
      e.eventDelay = plan.eventDelay[u];
      if (prev != nullptr && prev->events != nullptr) {
        e.events = prev->events;
        for (const auto& sp : last->ownedEvents)
          if (sp.get() == e.events) c->ownedEvents.push_back(sp);
      } else {
        auto ed = std::make_shared<EventDelay>(std::max(cfg_.eventCapacity, 64u) * 4);
        e.events = ed.get();
        c->ownedEvents.push_back(std::move(ed));
      }
    }
    if (!e.lines.empty() || e.events != nullptr) c->entries.push_back(std::move(e));
  }
  if (c->entries.empty() && (last == nullptr || last->entries.empty())) return Ok{};  // nothing runs, nothing to stop
  // MT.1: a line on a bus the running graph does not let its unit read needs a new graph first (the plan waits).
  bool covered = true;
  std::vector<const BusStore*> lineBuses;
  std::vector<uint32_t> lineClips;
  for (const Compensation::Entry& e : c->entries) {
    lineBuses.clear();
    lineClips.clear();
    for (const Compensation::Line& l : e.lines)
      if (l.line->bus != nullptr) lineBuses.push_back(l.line->bus.get());
      else lineClips.push_back(l.line->clip);  // MT.6
    covered = covered && coveredLocked(*e.unit, lineBuses, lineClips);
  }
  if (!covered)
    if (Status st = pushGraphLocked(makeGraph(*topoInflight_.back(), c.get())); !st.ok()) return st.error();
  c->graphSeq = graphLast_->seq;
  Compensation* raw = c.get();
  compInflight_.push_back(raw);
  if (!compRing_.tryPush(raw)) {
    compInflight_.pop_back();
    return projectError(ErrorCode::Overflow, "compensation: too many plans pending");
  }
  c.release();
  compLast_ = raw;
  ++nextCompSeq_;
  return Ok{};
}

bool ProjectProgram::compensating(uint32_t unit, uint32_t bus) const noexcept {  // RT-safe
  if (comp_ == nullptr || unit >= units_.size() || bus >= topo_->stores.size()) return false;
  const Unit& U = *units_[unit];
  if (U.compSeq != comp_->seq || U.compEntry == nullptr) return false;
  for (const Compensation::Line& l : U.compEntry->lines)
    if (l.line->bus.get() == topo_->stores[bus].get() && l.line->active) return true;
  return false;
}

void ProjectProgram::collectLocked() {
  for (auto& up : units_) {
    Unit& U = *up;
    const uint64_t through = U.retiredThrough.load(std::memory_order_acquire);
    size_t k = 0;
    while (k < U.inflight.size() && U.inflight[k]->seq <= through) {
      reclaimer_.retire(U.inflight[k], [](void* q) noexcept { delete static_cast<Packet*>(q); });
      ++k;
    }
    U.inflight.erase(U.inflight.begin(), U.inflight.begin() + static_cast<std::ptrdiff_t>(k));
  }
  const uint64_t current = topoCurrent_.load(std::memory_order_acquire);
  // Topologies older than the current one are no longer read.
  size_t k = 0;
  while (k < topoInflight_.size() && topoInflight_[k]->seq < current) {
    reclaimer_.retire(topoInflight_[k], [](void* q) noexcept { delete static_cast<Topology*>(q); });
    ++k;
  }
  topoInflight_.erase(topoInflight_.begin(), topoInflight_.begin() + static_cast<std::ptrdiff_t>(k));
  // T6.2: plans older than the one the audio thread runs are no longer read (a plan it dropped unused is older too).
  const uint64_t compNow = compCurrent_.load(std::memory_order_acquire);
  k = 0;
  while (k < compInflight_.size() && compInflight_[k]->seq < compNow) {
    reclaimer_.retire(compInflight_[k], [](void* q) noexcept { delete static_cast<Compensation*>(q); });
    ++k;
  }
  compInflight_.erase(compInflight_.begin(), compInflight_.begin() + static_cast<std::ptrdiff_t>(k));
  // MT.1: graphs older than the one the audio thread runs, once it has popped them from the ring (a topology's first
  // graph never was in it; one in the ring may be older than a topology's graph the audio thread switched to).
  const uint64_t graphNow = graphCurrent_.load(std::memory_order_acquire);
  const uint32_t inRing = graphRing_.sizeApprox();  // (the newest ring graphs, not popped yet)
  uint32_t ringSeen = 0;
  for (auto it = graphInflight_.end(); it != graphInflight_.begin();) {  // newest first: count the unpopped ring ones
    --it;
    Graph* g = *it;
    const bool unpopped = g->viaRing && ringSeen++ < inRing;
    if (!unpopped && g->seq < graphNow) {
      reclaimer_.retire(g, [](void* q) noexcept { delete static_cast<Graph*>(q); });
      it = graphInflight_.erase(it);
    }
  }
  // Zombies: gone once a later topology is current, or dead in the current one.
  const Topology* cur = nullptr;
  for (const Topology* t : topoInflight_)
    if (t->seq == current) cur = t;
  for (size_t i = 0; i < zombies_.size();) {
    auto& [seq, unit] = zombies_[i];
    bool gone = current > seq;
    if (!gone && current == seq && cur != nullptr)
      for (size_t s = 0; s < cur->order.size(); ++s)
        if (cur->order[s].unit == unit.get() && cur->alive[s].load(std::memory_order_acquire) == 0) gone = true;
    if (gone) {
      reclaimer_.retire(unit.release(), [](void* q) noexcept { delete static_cast<Unit*>(q); });
      zombies_.erase(zombies_.begin() + static_cast<std::ptrdiff_t>(i));
    } else {
      ++i;
    }
  }
  const size_t freed = reclaimer_.collect();
  freed_.fetch_add(freed, std::memory_order_relaxed);
}

size_t ProjectProgram::collect() {
  std::lock_guard lock(mutex_);
  const uint64_t before = freed_.load(std::memory_order_relaxed);
  collectLocked();
  return static_cast<size_t>(freed_.load(std::memory_order_relaxed) - before);
}

size_t ProjectProgram::imagesAlive() const {
  std::lock_guard lock(mutex_);
  size_t n = reclaimer_.pending();
  for (const auto& u : units_) n += u->inflight.size();
  for (const auto& z : zombies_) n += z.second->inflight.size();
  return n;
}

uint64_t ProjectProgram::imagesFreed() const { return freed_.load(std::memory_order_relaxed); }

const ProgramImage* ProjectProgram::lastPublished(uint32_t unit) const {
  std::lock_guard lock(mutex_);
  const Unit& U = *units_[unit];
  return U.last != nullptr ? U.last->image.get() : nullptr;
}

Result<uint64_t> ProjectProgram::resetState(uint32_t unit, std::span<const uint64_t> keys, std::span<const uint64_t> downstream) {
  std::lock_guard lock(mutex_);
  if (unit >= units_.size()) return projectError(ErrorCode::InvalidArgument, "no unit " + std::to_string(unit));
  Unit& U = *units_[unit];
  const uint64_t taken = U.resetTaken.load(std::memory_order_acquire);
  std::erase_if(U.resets, [&](const std::unique_ptr<Reset>& r) { return r->seq <= taken; });  // (no longer read)
  if (!U.resets.empty())
    return projectError(ErrorCode::Overflow, "unit '" + U.cfg.name + "': a state reset is pending; retry after a block");
  auto r = std::make_unique<Reset>();
  r->seq = U.nextReset++;
  r->keys.assign(keys.begin(), keys.end());
  std::sort(r->keys.begin(), r->keys.end());
  r->keys.erase(std::unique(r->keys.begin(), r->keys.end()), r->keys.end());
  r->downstream.assign(downstream.begin(), downstream.end());
  std::sort(r->downstream.begin(), r->downstream.end());
  r->downstream.erase(std::unique(r->downstream.begin(), r->downstream.end()), r->downstream.end());
  const uint64_t seq = r->seq;
  U.reset.store(r.get(), std::memory_order_release);
  U.resets.push_back(std::move(r));
  return seq;
}

uint64_t ProjectProgram::resetsTaken(uint32_t unit) const {
  std::lock_guard lock(mutex_);
  return unit < units_.size() ? units_[unit]->resetTaken.load(std::memory_order_acquire) : 0u;
}

// The audio thread (the unit's task), before the unit runs: a reset waiting for it is taken unless the unit crossfades
// (its old image runs too: wait for the fade to end) or has no image yet (wait). The request is never read again after
// resetTaken says so (resetState then frees it), so the clear below only compares pointers.
void ProjectProgram::takeReset(Unit& U, const Slot& s) noexcept {  // RT-safe
  Reset* r = U.reset.load(std::memory_order_acquire);
  if (r == nullptr || U.cur == nullptr || U.fadeFrom != nullptr) return;
  ProgramImage& image = *U.cur->image;
  const StateArena arena = image.stateArena();
  ResetCount n = executeReset(image.stateLayout(), std::span<const uint64_t>(r->keys.data(), r->keys.size()), arena);
  bool broken = false;  // a bus channel it produced in the last block holds a NaN / inf (bounded: its channels x frames)
  for (size_t c = 0; c < s.own.size() && !broken && !r->downstream.empty(); ++c)
    for (uint32_t i = 0; i < lastFrames_ && !broken; ++i) broken = !std::isfinite(s.own[c][i]);
  if (broken) {
    const ResetCount d = executeReset(image.stateLayout(), std::span<const uint64_t>(r->downstream.data(), r->downstream.size()), arena);
    n.entries += d.entries;
    n.bytes += d.bytes;
    ++U.stats.downstreamResets;
  }
  image.stateReset();
  // The unit runs this block (its outputs follow from the reset state at once, not after an idle unit's hold).
  U.quietBlocks = 0;
  U.dormant = false;
  U.tailsDone = false;
  ++U.stats.resets;
  U.stats.resetEntries = n.entries;
  U.stats.resetBytes = n.bytes;
  const uint64_t seq = r->seq;
  Reset* expected = r;
  U.reset.compare_exchange_strong(expected, nullptr, std::memory_order_acq_rel);  // (a newer one stays)
  U.resetTaken.store(seq, std::memory_order_release);
}

std::span<float> ProjectProgram::params(uint32_t unit) noexcept {  // RT-safe
  Packet* p = units_[unit]->cur;
  if (p == nullptr) return {};
  p->paramsGen = ~uint64_t{0};  // the caller may write: the next block reads them all
  p->paramsLent = true;
  return std::span<float>(p->params);
}

const ProgramImage* ProjectProgram::current(uint32_t unit) const noexcept {  // RT-safe
  const Packet* p = units_[unit]->cur;
  return p != nullptr ? p->image.get() : nullptr;
}

bool ProjectProgram::crossfading(uint32_t unit) const noexcept { return units_[unit]->fadeFrom != nullptr; }  // RT-safe

VoiceEngine* ProjectProgram::voices(uint32_t unit) noexcept { return units_[unit]->voices.get(); }  // RT-safe

const UnitStats& ProjectProgram::unitStats(uint32_t unit) const noexcept { return units_[unit]->stats; }  // RT-safe

const float* ProjectProgram::bus(uint32_t b, uint16_t channel) const noexcept {  // RT-safe
  return topo_->stores[b]->channel(channel);
}

// Non-RT: the topology's store index (Topology::index), then per slot the buses of `stores` holding its channels.
void ProjectProgram::ownStoresOf(Topology& t) {
  t.index.clear();
  t.index.reserve(t.stores.size() + t.extra.size());
  for (const auto& b : t.stores) t.index.emplace_back(b->data.data(), b.get(), false);
  for (const auto& b : t.extra) t.index.emplace_back(b->data.data(), b.get(), true);
  sortStoreIndex(t.index);
  for (Slot& s : t.order) {
    s.ownStores.clear();
    for (const float* ch : s.own)
      if (const size_t k = storePos(t.index, ch); k < t.index.size() && !std::get<2>(t.index[k]))
        s.ownStores.push_back(std::get<1>(t.index[k]));
    std::sort(s.ownStores.begin(), s.ownStores.end());
    s.ownStores.erase(std::unique(s.ownStores.begin(), s.ownStores.end()), s.ownStores.end());
  }
}

void ProjectProgram::recordsOf(Topology& t, const ProjectLayout& layout) const {  // non-RT (RT.2)
  if (layout.busRecord.empty()) return;
  t.records.assign(std::max(cfg_.numClipSlots, 1u), nullptr);
  for (size_t b = 0; b < layout.busRecord.size() && b < t.stores.size(); ++b)
    if (layout.busRecord[b] < t.records.size()) t.records[layout.busRecord[b]] = t.stores[b].get();
}

void ProjectProgram::viewsOf(Topology& t, const ProjectLayout& layout) {  // non-RT (VS.1)
  for (size_t b = 0; b < layout.busView.size() && b < t.stores.size(); ++b) {
    const uint32_t slot = layout.busView[b];
    if (slot >= kMaxSourceSlots) continue;
    if (t.views.size() <= slot) t.views.resize(slot + 1, nullptr);
    t.views[slot] = t.stores[b].get();
  }
}

void ProjectProgram::setSourceTaps(std::shared_ptr<const SourceTaps> taps) {  // non-RT (VS.1)
  using Held = std::shared_ptr<const SourceTaps>;
  auto next = taps != nullptr && taps->clock != nullptr ? std::make_unique<Held>(std::move(taps)) : nullptr;
  // Published and retired under one lock: two callers retire in the order they published.
  std::lock_guard lock(mutex_);
  if (const Held* old = sourceTaps_.exchange(next.release(), std::memory_order_acq_rel)) reclaimer_.retire(const_cast<Held*>(old));
}

// VS.1: the looked-at sources' buses into their rings, and where in the song the block was. The one call is in process(),
// right after afterUnits (transport_ still describes this block).
const SourceTaps* ProjectProgram::writeSourceTaps(uint32_t n) noexcept {  // RT-safe
  const std::shared_ptr<const SourceTaps>* held = sourceTaps_.load(std::memory_order_acquire);  // (x86: a plain load)
  if (held == nullptr || n == 0) return nullptr;
  const SourceTaps& s = **held;
  SourceClock& clock = *s.clock;
  const uint64_t frame = clock.frame.load(std::memory_order_relaxed);
  const std::vector<BusStore*>& views = topo_->views;
  for (const SourceTaps::Entry& e : s.taps) {
    SourceTap& tap = *e.tap;
    const uint64_t written = tap.ring.written();
    if (tap.origin.load(std::memory_order_relaxed) == SourceTap::kNever) tap.origin.store(frame - written, std::memory_order_release);
    BusStore* b = e.slot < views.size() ? views[e.slot] : nullptr;
    if (b == nullptr || b->silent) {
      const float* zeros[1] = {zeros_.data()};
      tap.ring.writeInRow(zeros, 1, n, 1u);
      continue;
    }
    const float* ch[2] = {b->channel(0), b->channel(b->width > 1 ? 1 : 0)};
    tap.loud.store(written + n, std::memory_order_release);  // before the frames: a reader that sees them sees this
    tap.ring.writeInRow(ch, 2, n);
  }
  constexpr auto kTicks = static_cast<double>(kPpq);
  const TransportSnapshot& t = transport_;
  const uint32_t jump = std::min(t.jumpFrame, n);
  if (jump > 0) (void)clock.pieces.tryPush({frame, jump, t.playing, t.beat * kTicks, t.playing ? t.beatsPerFrame * kTicks : 0.0});
  if (jump < n) (void)clock.pieces.tryPush({frame + jump, n - jump, true, t.jumpBeat * kTicks, t.jumpBeatsPerFrame * kTicks});
  clock.frame.store(frame + n, std::memory_order_release);
  return &s;  // (stands until process() is done: retired sets are freed after quiescent())
}

// VS.52 (added_solo.h): what a chain adds, instead of the output bus that lies in the device's block already. (A mono bus lies on
// every channel: so does what is made of it.)
void ProjectProgram::playAdded(const SourceTaps* s, const AudioBlock& block, uint32_t off, uint32_t n, uint32_t numOut) noexcept {  // RT-safe
  float* const out[2] = {numOut > 0 ? block.out[0] + off : nullptr, numOut > 1 ? block.out[1] + off : nullptr};
  const uint32_t ch = std::min(numOut, 2u);
  AddedSolo::Played p;
  if (s != nullptr && s->solo != nullptr) p = s->solo->play(s->added, s->clock->frame.load(std::memory_order_relaxed), out, ch, n);
  else p.broke = addedStep_.heard();
  if (p.heard || addedStep_.busy()) addedStep_.block(out, ch, n, p.heard, p.broke);
  addedHides_ = p.hides;
  if (topo_->output != nullptr && topo_->output->width == 1)
    for (uint32_t c = 2; c < numOut; ++c) std::memcpy(block.out[c] + off, out[0], sizeof(float) * n);
}

const float* ProjectProgram::recordSource(uint32_t source, uint16_t channel) const noexcept {  // RT-safe
  const Topology* t = topo_;
  if (t == nullptr || source >= t->records.size() || t->records[source] == nullptr) return nullptr;
  BusStore* b = t->records[source];
  return b->channel(std::min<uint16_t>(channel, static_cast<uint16_t>(b->width - 1)));
}

uint32_t ProjectProgram::numBuses() const noexcept { return static_cast<uint32_t>(topo_->stores.size()); }  // RT-safe

float ProjectProgram::unitPeak(const Slot& s) const noexcept {  // RT-safe
  float peak = 0.0f;
  for (const float* ch : s.own) peak = std::max(peak, peakAbs(ch, lastFrames_));
  return peak;
}

// MT.1: runs in the unit's task (or the preamble, at a topology switch); the param block it links is adopted by the
// preamble first (M4: links reserved after the block's adoption check), never here (other units read params_).
// AF.2: `instant`: the unit sleeps (its live side does not run): no fade.
void ProjectProgram::install(Unit& U, const Slot& s, Packet* p, bool instant) noexcept {  // RT-safe
  ++U.stats.swaps;
  U.quietBlocks = 0;  // a new image runs (idle units)
  U.idle = false;
  U.dormant = false;  // T1.x-silence: until the new image says so itself
  U.tailsDone = false;
  U.stats.sequence = p->seq;
  Packet* old = U.cur;
  if (old == nullptr) {  // the unit's first image
    if (U.voices) U.voices->attach(p->binding.get(), nullptr);
    U.cur = p;
    ++U.stats.instantSwaps;
    U.stats.transferBytes = 0;
    return;
  }
  bool fade = p->mode == SwapMode::Crossfade && !instant;
  if (p->mode == SwapMode::Auto && !instant)
    fade = transport_.playing || (U.voices && U.voices->activeGroups() > 0) || unitPeak(s) > silence_;
  const StateArena from = old->image->stateArena(), to = p->image->stateArena();
  const uint32_t* groupMask = U.voices && U.cfg.voice.resetOnNoteOn ? U.voices->laneMasks() : nullptr;
  executeTransfer(p->plan, from, to, groupMask);
  uint64_t bytes = p->plan.globalBytes;
  const uint32_t groups = std::min({p->plan.voiceGroups, from.voiceGroups, to.voiceGroups});
  for (uint32_t g = 0; g < groups; ++g)
    if (groupMask == nullptr || groupMask[g] != 0) bytes += p->plan.voiceBytes;
  U.stats.transferBytes = bytes;
  for (const auto& [dst, src] : p->paramMap) p->params[dst] = old->params[src];
  p->paramsGen = ~uint64_t{0};
  if (U.voices) U.voices->attach(p->binding.get(), fade ? old->binding.get() : nullptr);
  U.cur = p;
  if (fade) {
    U.fadeFrom = old;
    U.fadePos = 0;
    U.fadeLen = p->fadeFrames;
    ++U.stats.crossfades;
  } else {
    U.retiredThrough.store(old->seq, std::memory_order_release);
    ++U.stats.instantSwaps;
  }
}

void ProjectProgram::maybeSwitchTopology() noexcept {  // RT-safe
  if (topoPending_ == nullptr && !topoRing_.tryPop(topoPending_)) return;
  Topology& t = *topoPending_;
  for (const auto& [idx, p] : t.swaps) {
    Unit& U = *t.order[idx].unit;
    // BIGSET-5: images still queued that would swap without a fade (an Instant one: a JIT image; the unit's first) are
    // made current here, in publish order, instead of holding the switch for a block: a note that starts in that block on a
    // new track has no unit to play it, and nothing starts it later. At most the ring's few packets, a state copy each.
    // (A unit with an understudy installs in its own task: installAsleep. A packet whose graph is not running yet waits.)
    if (U.fadeFrom == nullptr && U.next == nullptr && U.understudy.load(std::memory_order_acquire) == nullptr)
      for (Packet** f = U.ring.front(); f != nullptr; f = U.ring.front()) {
        Packet* q = *f;
        if ((q->mode != SwapMode::Instant && U.cur != nullptr) || q->graphSeq > graph_->seq) break;
        U.ring.popFront();
        if (q->paramsNeeded > numParams_) adoptProjectParams();
        install(U, t.order[idx], q, true);
      }
    if (U.fadeFrom != nullptr || U.next != nullptr || !U.ring.emptyApprox()) {  // its earlier images first
      ++stats_.topologyWaitBlocks;
      return;
    }
  }
  // AF.2: the live sides of sleeping units that get an image or lose their understudy, all of them or none (one is being
  // cleared: the next block).
  const auto sleeper = [](Unit& U) noexcept -> Understudy* {
    Understudy* us = U.understudy.load(std::memory_order_acquire);
    return us != nullptr && us->phase == SleepPhase::Asleep ? us : nullptr;
  };
  bool taken = true;
  for (const auto& [idx, p] : t.swaps)
    if (Understudy* us = sleeper(*t.order[idx].unit)) taken = taken && us->hold();
  for (Unit* U : t.evict)
    if (Understudy* us = sleeper(*U)) taken = taken && us->hold();
  if (!taken) {
    for (const auto& [idx, p] : t.swaps)
      if (Understudy* us = sleeper(*t.order[idx].unit)) us->give();
    for (Unit* U : t.evict)
      if (Understudy* us = sleeper(*U)) us->give();
    ++stats_.topologyWaitBlocks;
    return;
  }
  for (BusStore* b : t.zeroAtSwitch) std::memset(b->data.data(), 0, sizeof(float) * b->data.size());
  topo_ = topoPending_;
  topoPending_ = nullptr;
  graph_ = t.graph;  // MT.1: its first graph (a later one comes through the ring)
  graphCurrent_.store(graph_->seq, std::memory_order_release);
  rankIn_ = 0;
  trial_.retrial(stats_.blocks, true);  // MT.1b / MT.5: a new topology: a fresh serial sample, then a new trial
  for (const auto& [idx, p] : t.swaps) {
    if (p->paramsNeeded > numParams_) adoptProjectParams();
    Unit& U = *t.order[idx].unit;
    install(U, t.order[idx], p, sleeper(U) != nullptr);  // (AF.2: without running it)
  }
  for (Unit* U : t.evict) evictUnderstudy(*U);
  for (const auto& [idx, p] : t.swaps)
    if (Understudy* us = sleeper(*t.order[idx].unit)) us->give();
  ++stats_.topologySwitches;
  topoCurrent_.store(t.seq, std::memory_order_release);
}

void ProjectProgram::maybeSwitchCompensation() noexcept {  // RT-safe
  for (;;) {
    if (compPending_ == nullptr && !compRing_.tryPop(compPending_)) return;
    Compensation& c = *compPending_;
    if (c.topoSeq > topo_->seq) return;  // made for a topology the audio thread has not switched to yet
    if (c.topoSeq == topo_->seq && c.graphSeq > graph_->seq) return;  // MT.1: its lines' edges are not running yet
    if (c.topoSeq == topo_->seq) {
      for (const Compensation::Entry& e : c.entries) {
        e.unit->compEntry = &e;
        e.unit->compSeq = c.seq;
        for (const Compensation::Line& l : e.lines) {
          DelayLine& L = *l.line;
          // A new line of a unit that has not played yet (the first plan of a program) starts at its tap: nothing to
          // fade from.
          if (L.prev == nullptr && !L.active && L.delay == 0 && (e.unit->cur == nullptr || stats_.blocks == 0)) {
            L.delay = l.delay;
            if (stats_.blocks != 0) L.fill = L.fillOf(l.delay, fadeFrames10ms_);  // BR22.N: its source may be sounding
            L.setActive(l.delay != 0);
            continue;
          }
          if (L.prev == nullptr || L.copySrc != nullptr || L.copied.load(std::memory_order_relaxed)) continue;
          // A larger ring replacing a line: its history, taps and fade (M6 review M2: the history over the next blocks,
          // runLine / copyStep). The line that plays now: the one it replaces, or, while that one still copies its
          // own history, the one that one copies from (a second growth within the copy).
          DelayLine* P = L.prev;
          while (P->prev != nullptr && !P->copied.load(std::memory_order_relaxed)) {
            if (P->copySrc != nullptr) {
              P = P->copySrc;
              break;
            }
            P = P->prev;  // never ran (its plan was dropped unused): what it would have replaced
          }
          L.age = std::min(P->age, P->size);  // (what is copied; pushLine counts on)
          L.write = 0;  // the history ends just before frame 0 of the larger ring (laid out by copyStep)
          if (!P->active || P->silentRun >= P->size) {  // nothing to copy: bypassed, or only zeros (L's ring is zeros)
            adoptLine(L, *P);
            L.silentRun = uint64_t{1} << 62;
            L.copied.store(true, std::memory_order_release);
            continue;
          }
          L.copySrc = P;
          L.copyFrom = P->write;
          L.copyDone = 0;
          c.copying = true;
          L.silentRun = P->silentRun;
          L.setActive(P->active);  // (the reader reads P's block through L meanwhile)
        }
      }
      for (const Compensation::Entry& e : c.entries)  // MT.1: a line carried over may still copy its history
        for (const Compensation::Line& l : e.lines) c.copying = c.copying || l.line->copySrc != nullptr;
      comp_ = compPending_;
      compCurrent_.store(c.seq, std::memory_order_release);
    }
    // (A plan for an older topology is dropped unused: its units may be gone.)
    compPending_ = nullptr;
  }
}

// A larger line takes over the state of the line it replaces (its history is in, or there is none).
void ProjectProgram::adoptLine(DelayLine& L, const DelayLine& P) noexcept {  // RT-safe
  L.setActive(P.active);
  L.delay = P.delay;
  L.from = P.from;
  L.fadePos = P.fadePos;
  L.fadeLen = P.fadeLen;
  L.fill = P.fill;
  L.fromFill = P.fromFill;
  L.outSilent = P.outSilent;
}

// The push half of runLine: this block of the line's source into its ring (and mirror).
void ProjectProgram::pushLine(DelayLine& L, uint32_t frames) noexcept {  // RT-safe
  // Its source: a bus, or (T6.2b) a clip slot of the timeline's clip player.
  const float* const* clipCh = L.src == nullptr ? cfg_.clipIn + static_cast<size_t>(L.clip) * kClipChannels : nullptr;
  const bool silent = L.src != nullptr ? *L.srcSilent : cfg_.clipActive[L.clip] == 0;
  // Push: [at, at + first) and the wrapped [0, rest); what lands below `mirror` is written to the mirror too.
  const uint32_t at = L.write, first = std::min(frames, L.size - at), rest = frames - first;
  const uint32_t mirrored = at < L.mirror ? std::min(first, L.mirror - at) : 0u;
  if (silent) {
    if (L.silentRun < L.size)
      for (uint16_t c = 0; c < L.width; ++c) {
        float* r = L.chan(c);
        std::memset(r + at, 0, sizeof(float) * first);
        if (mirrored != 0) std::memset(r + L.size + at, 0, sizeof(float) * mirrored);
        if (rest != 0) {
          std::memset(r, 0, sizeof(float) * rest);
          std::memset(r + L.size, 0, sizeof(float) * rest);
        }
      }
    if (L.silentRun < (uint64_t{1} << 62)) L.silentRun += frames;
  } else {
    for (uint16_t c = 0; c < L.width; ++c) {
      float* r = L.chan(c);
      const float* x = L.src != nullptr ? L.src + static_cast<size_t>(c) * L.srcStride
                       : clipCh[c] != nullptr ? clipCh[c]
                                              : zeros_.data();
      copyBlock(r + at, x, first);
      if (mirrored != 0) copyBlock(r + L.size + at, x, mirrored);
      if (rest != 0) {
        copyBlock(r, x + first, rest);
        copyBlock(r + L.size, x + first, rest);
      }
    }
    L.silentRun = 0;
  }
  L.write = rest != 0 || at + frames == L.size ? rest : at + frames;
  if (L.age < (1u << 31)) L.age += frames;
}

// M6 review M2: one block of a grown line's history copy. The history (copySrc's ring, oldest first from copyFrom)
// lands at the end of L's ring, before frame 0 where L's pushes started at the switch. Each block copies at least
// twice its frames (so the copy stays ahead of copySrc's pushes, which overwrite its oldest frames, and of L's, which
// overwrite the slots below the history), more while the block's budget (kCopyFloatsPerFrame per frame, shared by every
// line) lasts. True: the history is in and L took copySrc's state (it plays from this block on). False: copySrc played
// this block, L took the push, the reader reads copySrc's block through L.
bool ProjectProgram::copyStep(DelayLine& L, uint32_t frames) noexcept {  // RT-safe
  DelayLine& P = *L.copySrc;
  if (P.active) {
    const uint32_t n = L.copyQuota;  // MT.1: its share of the block's budget (planCopies; the stats are counted there)
    const uint32_t s0 = L.copyFrom + L.copyDone < P.size ? L.copyFrom + L.copyDone : L.copyFrom + L.copyDone - P.size;
    const uint32_t a = std::min(n, P.size - s0), b = n - a;  // two spans of P's ring
    const uint32_t d0 = L.size - P.size + L.copyDone;
    for (uint16_t ch = 0; ch < std::min(L.width, P.width); ++ch) {
      const float* src = P.chan(ch);
      float* dst = L.chan(ch);
      std::memcpy(dst + d0, src + s0, sizeof(float) * a);
      if (b != 0) std::memcpy(dst + d0 + a, src, sizeof(float) * b);
      if (d0 < L.mirror)  // (a history that starts inside the mirrored frames)
        std::memcpy(dst + L.size + d0, dst + d0, sizeof(float) * (std::min(d0 + n, L.mirror) - d0));
    }
    L.copyDone += n;
  }
  // Done (or copySrc was bypassed meanwhile: L is too, and its ring is cleared when it starts again).
  if (!P.active || L.copyDone >= P.size) {
    adoptLine(L, P);
    L.copySrc = nullptr;
    L.copied.store(true, std::memory_order_release);
    std::atomic_ref<uint64_t>(stats_.lineCopies).fetch_add(1, std::memory_order_relaxed);  // (rare; any thread)
    return true;
  }
  runLine(P, P.delay, frames);  // (P copies nothing: it is the line that plays)
  pushLine(L, frames);
  L.setActive(P.active);
  L.outSilent = P.outSilent;
  L.outBase = P.outBase;
  L.outStride = P.outStride;
  return false;
}

void ProjectProgram::runLine(DelayLine& L, uint32_t target, uint32_t frames) noexcept {  // RT-safe
  if (L.copySrc != nullptr && !copyStep(L, frames)) return;  // M6 review M2: its history is still being copied
  if (L.fadeLen == 0 && target != L.delay) {
    // A bypassed line's ring is stale: zeros from here (bounded by the ring), unless it holds only zeros already (a
    // fresh ring, or one that was silent through its whole length: M6 review M2).
    if (!L.active) {
      if (L.silentRun < L.size) std::memset(L.ring.data(), 0, sizeof(float) * L.ring.size());
      L.silentRun = uint64_t{1} << 62;
      L.age = 0;
      L.fill = {};
    }
    L.from = L.delay;
    L.fromFill = L.fill;
    L.fill = L.fillOf(target, fadeFrames10ms_);
    L.delay = target;
    L.fadePos = 0;
    L.fadeLen = fadeFrames10ms_;
    L.setActive(true);
  }
  if (!L.active) return;
  const uint32_t at = L.write;
  pushLine(L, frames);
  const uint32_t maxTap = std::max(L.delay, L.fadeLen != 0 ? L.from : 0u);
  L.outSilent = L.silentRun >= static_cast<uint64_t>(maxTap) + frames;
  if (!L.outSilent) {
    // Read: the tap is contiguous (the mirror), so the reader reads the ring in place; a fade writes its blend.
    // (taps ≤ size − one block: no wrap below 0 after one add)
    const uint32_t i = at >= L.delay ? at - L.delay : at + L.size - L.delay;
    if (L.fadeLen == 0 && L.fill.rise == 0) {
      L.outBase = L.ring.data() + i;
      L.outStride = static_cast<size_t>(L.size) + L.mirror;
    } else if (L.fill.rise != 0 || L.fromFill.rise != 0) {  // BR22.N: rare (while the line fills after a change)
      const uint32_t j = at >= L.from ? at - L.from : at + L.size - L.from;
      auto gain = [](const DelayLine::Fill& t, uint32_t f) {
        const uint32_t p = t.pos + f;
        return t.rise == 0 || p >= t.wait + t.rise ? 1.0f
               : p < t.wait                        ? 0.0f
                                                   : static_cast<float>(p - t.wait + 1) / static_cast<float>(t.rise + 1);
      };
      for (uint16_t c = 0; c < L.width; ++c) {
        const float* r = L.chan(c);
        float* out = L.fade.data() + static_cast<size_t>(c) * stride_;
        for (uint32_t f = 0; f < frames; ++f) {
          const float b = r[i + f] * gain(L.fill, f);
          const uint32_t p = L.fadePos + f + 1;
          if (p >= L.fadeLen) {
            out[f] = b;
          } else {
            const float a = r[j + f] * gain(L.fromFill, f);
            out[f] = a + static_cast<float>(p) / static_cast<float>(L.fadeLen) * (b - a);
          }
        }
      }
      L.outBase = L.fade.data();
      L.outStride = stride_;
    } else {  // from the old tap to the new one (ProgramHost's linear fade)
      const uint32_t j = at >= L.from ? at - L.from : at + L.size - L.from;
      for (uint16_t c = 0; c < L.width; ++c) {
        const float* r = L.chan(c);
        crossfade(L.fade.data() + static_cast<size_t>(c) * stride_, r + j, r + i, frames, L.fadePos, L.fadeLen);
      }
      L.outBase = L.fade.data();
      L.outStride = stride_;
    }
  }
  if (L.fill.rise != 0 || L.fromFill.rise != 0)
    for (DelayLine::Fill* t : {&L.fill, &L.fromFill})
      if (t->rise != 0 && (t->pos += frames) >= t->wait + t->rise) *t = {};
  if (L.fadeLen != 0) {
    L.fadePos += frames;
    if (L.fadePos >= L.fadeLen) {
      L.fadeLen = 0;
      L.fromFill = {};
      if (L.delay == 0) L.setActive(false);  // faded out: bypassed from the next block on
    }
  }
}

void ProjectProgram::delayEvents(Unit& U, EventDelay& d, uint32_t delay, uint32_t frames, int64_t time) noexcept {  // RT-safe
  const EventList in = U.eventBuf.list();
  if (delay == 0 && d.count == 0) return;  // nothing held: the events pass as they are
  const auto cap = static_cast<uint32_t>(d.items.size());
  for (uint32_t i = 0; i < in.count; ++i) {
    const NoteEvent& ev = in.events[i];
    const bool off = ev.kind == NoteEventKind::NoteOff || ev.kind == NoteEventKind::AllNotesOff ||
                     ev.kind == NoteEventKind::AllSoundOff;
    // M6 review L10: the off of a note whose on was dropped is dropped too (it would take the room of a held note's).
    if (ev.kind == NoteEventKind::NoteOff && d.numDroppedIds != 0 && d.forgetDropped(ev.noteId)) continue;
    if (d.count == cap) {
      // Full. An off takes the place of the newest held event that is not one (a note-on, which then never sounds,
      // or a pitch change): an off is never dropped while anything else is held. Anything else is dropped.
      bool room = false;
      if (off)
        for (uint32_t k = d.count; k-- > 0;) {
          const NoteEvent& h = d.items[(d.head + k) % cap].e;
          if (h.kind == NoteEventKind::NoteOff || h.kind == NoteEventKind::AllNotesOff || h.kind == NoteEventKind::AllSoundOff)
            continue;
          if (h.kind == NoteEventKind::NoteOn) d.dropOn(h.noteId);
          for (uint32_t m = k; m + 1 < d.count; ++m) d.items[(d.head + m) % cap] = d.items[(d.head + m + 1) % cap];
          --d.count;
          room = true;
          break;
        }
      ++d.dropped;
      std::atomic_ref<uint64_t>(stats_.eventDelayDrops).fetch_add(1, std::memory_order_relaxed);  // (rare; any thread)
      if (!room) {
        if (ev.kind == NoteEventKind::NoteOn) d.dropOn(ev.noteId);
        continue;
      }
    }
    // Time order is kept (a shorter delay than the held events' never moves an event before them).
    const int64_t at = std::max(d.lastAt, time + static_cast<int64_t>(ev.frame) + delay);
    d.items[(d.head + d.count) % cap] = {at, ev};
    ++d.count;
    d.lastAt = at;
  }
  U.eventBuf.clear();
  const int64_t end = time + frames;
  while (d.count > 0 && d.items[d.head].at < end) {
    NoteEvent e = d.items[d.head].e;
    e.frame = static_cast<uint32_t>(std::max<int64_t>(0, d.items[d.head].at - time));
    U.eventBuf.push(e);
    d.head = (d.head + 1) % cap;
    --d.count;
  }
}

bool ProjectProgram::runUnit(Unit& U, const Slot& s, uint32_t frames, int64_t time, WorkerLocal& w) noexcept {  // RT-safe
  if (U.next != nullptr) {  // MT.1: popped by the preamble (only while the unit did not fade)
    install(U, s, U.next);
    U.next = nullptr;
  }
  takeReset(U, s);  // MX.19 (one load while none waits)
  Packet* p = U.cur;
  if (p == nullptr) return false;  // no image yet: its buses keep reading zeros
  Packet* old = U.fadeFrom;
  // T6.2: this unit's compensation (its delay lines run first, in its own slot: see the header).
  const Compensation::Entry* ce = comp_ != nullptr && U.compSeq == comp_->seq ? U.compEntry : nullptr;
  if (ce != nullptr)
    for (const Compensation::Line& l : ce->lines) runLine(*l.line, l.delay, frames);
  const bool plainEvents = !U.voices && U.cfg.eventSlot != kNoSlot;  // VP.4: an instrument plugin's unit
  if (U.voices || plainEvents) {
    if (s.events.fn == nullptr) U.eventBuf.clear();  // MT.1: else the events task filled it for this block
    if (ce != nullptr && ce->events != nullptr) delayEvents(U, *ce->events, ce->eventDelay, frames, time);
  }
  // T6.2: the packets' slot → delay line maps, rebuilt when the plan changed (O(slots · lines), once per plan): every
  // other block costs one lookup per slot.
  auto mapLines = [&](Packet& q) noexcept {
    if (q.lineSeq == comp_->seq) return;
    q.lineSeq = comp_->seq;
    auto lineOf = [&](const BusStore* b) noexcept -> DelayLine* {
      for (const Compensation::Line& l : ce->lines)
        if (l.line->bus.get() == b) return l.line;
      return nullptr;
    };
    q.numCompSlots = 0;
    for (size_t k = 0; k < q.inStoreOf.size(); ++k) {
      q.inLine[k] = q.inStoreOf[k] != nullptr ? lineOf(q.inStoreOf[k]) : nullptr;  // (clip lines have no store)
      q.inLive[k] = q.inPtrs[k];
      if (q.inLine[k] != nullptr) q.compSlots[q.numCompSlots++] = static_cast<uint32_t>(k);
    }
    for (size_t k = 0; k < q.inStores.size(); ++k) q.storeLine[k] = lineOf(q.inStores[k]);
  };
  if (ce != nullptr) {
    mapLines(*p);
    if (old != nullptr) mapLines(*old);
  }
  // T6.7 / RT.2: the unit's track inputs (device channels of this block; null: silence), into its slots' pointers
  // (process() clears them again once it ran: clearTrackIn).
  bool liveInput = false;
  std::vector<const float*>& trackIn = *w.trackIn;  // MT.1: this thread's table
  if (const uint32_t inputs = U.inputs.load(std::memory_order_relaxed); inputs != 0 && blockIn_ != nullptr)
    for (uint32_t k = 0; k < inputs && k < kMaxUnitInputs; ++k) {
      const uint64_t inp = U.input[k].load(std::memory_order_relaxed);
      const auto first = static_cast<uint32_t>(inp & 0xFFFFu), n = static_cast<uint32_t>(inp >> 16 & 0x3u);
      const auto slot = static_cast<size_t>(inp >> 32);
      if (n == 0 || 2 * slot + 1 >= trackIn.size()) continue;
      for (uint32_t c = 0; c < 2; ++c) {
        const uint32_t ch = first + std::min(c, n - 1);
        const float* x = ch < blockNumIn_ && blockIn_[ch] != nullptr ? blockIn_[ch] + blockInOff_ : nullptr;
        trackIn[2 * slot + c] = x;
        liveInput = liveInput || x != nullptr;
      }
    }
  // Whether a bus (through its delay line, if one runs) reads silent for this unit.
  auto silentVia = [](const BusStore* b, const DelayLine* l) noexcept {
    return l != nullptr && l->active ? l->outSilent : b->silent;
  };
  // T6.2b: a clip slot's line in this unit's plan entry (null: the slot is not delayed), and whether the slot reads
  // silent for it.
  const bool clipLines = ce != nullptr && !ce->clipIn.empty();
  auto clipLine = [&](uint32_t k) noexcept -> const DelayLine* {
    for (const Compensation::Line& l : ce->lines)
      if (l.line->bus == nullptr && l.line->clip == k) return l.line->active ? l.line : nullptr;
    return nullptr;
  };
  auto clipSilent = [&](uint32_t k) noexcept {
    const DelayLine* l = clipLines ? clipLine(k) : nullptr;
    return l != nullptr ? l->outSilent : cfg_.clipActive[k] == 0;
  };
  // The params this packet links, read only when a project param may have been written since it last did (M4 review L1).
  // AQ.16: only one that has another value now keeps the unit awake and costs its image the param pass
  // (T5.x-perf-audio: ProcessContext::paramsUnchanged). There is one generation for all params: a moving automation lane
  // or a turned knob anywhere used to cost every unit that pass in each block.
  if (p->paramsGen != blockGen_) {
    p->paramsGen = blockGen_;
    for (const auto& [slot, param] : p->paramLinks) {
      const float v = params_[param];
      if (std::bit_cast<uint32_t>(v) == std::bit_cast<uint32_t>(p->params[slot])) continue;
      p->params[slot] = v;
      p->paramsMoved = true;
    }
  }
  // A curve published since (dsp::CurveSlot; no param moves with it): the unit runs, and its image finds the change itself.
  bool curvesMoved = false;
  if (const uint32_t gen = dsp::CurveSlot::generation(); p->curveGen != gen) {
    p->curveGen = gen;
    curvesMoved = p->image->curvesMoved();
  }
  if (cfg_.idleUnits) {
    // Idle units (see the header): bit-exact skip of a unit that would change nothing — proven by the compiler
    // (idleAfterBlocks: settled gains only), or reported by its image after its last block (T1.x-silence: dormant,
    // every sleepable region asleep, nothing else keeping state, outputs silent).
    // (BR22.F: a display began to look: one block runs, so that its tap gets the values there are.)
    bool quiet = old == nullptr && !liveInput && !viewArrived_ && (!U.voices || (U.voices->liveVoices() == 0 && U.eventBuf.list().count == 0));
    // (CP.7: a dormant unit does not hear a bus whose every gain rests on 0; a param that opens one ends `quiet` below.)
    const uint8_t* deaf = U.dormant ? p->storeClosed.data() : nullptr;
    for (size_t k = 0; k < p->inStores.size() && quiet; ++k)
      quiet = (ce != nullptr ? silentVia(p->inStores[k], p->storeLine[k]) : p->inStores[k]->silent) || (deaf != nullptr && deaf[k] != 0);
    for (uint32_t k : p->clipSlots) quiet = quiet && clipSilent(k);  // T5.4: no audio from its clips (T6.2b: delayed)
    quiet = quiet && !p->paramsMoved && !curvesMoved;
    U.quietBlocks = quiet ? U.quietBlocks + 1 : 0;
    if ((p->idleAfter != 0 && U.quietBlocks > p->idleAfter) || (U.dormant && quiet)) {
      U.tailsDone = true;  // settled gains (idleAfterBlocks' proof), or every sleepable region asleep (dormant)
      if (!U.idle) {
        for (float* ch : s.own) std::memset(ch, 0, sizeof(float) * stride_);
        for (BusStore* b : s.ownStores) b->silent = true;  // (MT.0 §5: its own list, not a scan of every bus)
        U.idle = true;
      }
      if (U.voices) U.voices->advanceIdle(frames);
      if (p->movesIdle) p->image->advanceIdle(frames);  // CP.7: its LFOs go on
      for (TapRing* t : p->signalTaps) t->hold(frames);  // BR.C, BR22.F: what stands there (nothing when unwatched)
      ++U.stats.idleBlocks;
      return false;
    }
  }
  if (U.idle) {
    U.idle = false;
    for (BusStore* b : s.ownStores) b->silent = false;
  }
  // T6.2: a compensated input reads its delay line's block (or the zeros, once the line reads only silence); the other
  // slots keep their bus (mapLines). O(compensated slots).
  auto live = [&](Packet& q) noexcept {
    for (uint32_t i = 0; i < q.numCompSlots; ++i) {
      const uint32_t k = q.compSlots[i];
      const DelayLine* l = q.inLine[k];
      q.inLive[k] = !l->active    ? q.inPtrs[k]
                    : l->outSilent ? zeros_.data()
                                   : l->outBase + static_cast<size_t>(q.inChannel[k]) * l->outStride;
    }
  };
  // T6.2b: the clip table of a unit with delayed clip slots: its slots' channels as the lines read them.
  auto liveClips = [&](const Packet& q) noexcept {
    for (uint32_t k : q.clipSlots) {
      const DelayLine* l = clipLine(k);
      for (uint32_t c = 0; c < kClipChannels; ++c) {
        const size_t i = static_cast<size_t>(k) * kClipChannels + c;
        ce->clipIn[i] = l == nullptr ? cfg_.clipIn[i] : l->outSilent ? zeros_.data() : l->outBase + c * l->outStride;
      }
    }
  };
  if (clipLines) {
    liveClips(*p);
    if (old != nullptr) liveClips(*old);
  }
  for (size_t k = 0; k < p->inStoreOf.size(); ++k) p->inSilent[k] = p->inStoreOf[k] == nullptr || p->inStoreOf[k]->silent;
  if (ce != nullptr) {
    live(*p);
    if (old != nullptr) live(*old);
    for (uint32_t i = 0; i < p->numCompSlots; ++i) {
      const uint32_t k = p->compSlots[i];
      if (p->inLine[k]->active) p->inSilent[k] = p->inLine[k]->outSilent;
    }
  }
  // PF.4b: the block's shared fields are in unitCtx_ (process()); MT.1: each thread copies them into its own context
  // once per block. This unit's are set here, and every field an image or a voice engine writes is reset.
  ProcessContext& ctx = w.ctx;
  if (w.stamp != blockStamp_) {
    w.stamp = blockStamp_;
    ctx.frames = unitCtx_.frames;
    ctx.sampleRate = unitCtx_.sampleRate;
    ctx.sampleTime = unitCtx_.sampleTime;
    ctx.transport = unitCtx_.transport;
    ctx.numClipSlots = unitCtx_.numClipSlots;
    ctx.numTrackIn = unitCtx_.numTrackIn;
  }
  ctx.viewArrived = viewArrived_;  // BR22.F
  ctx.inSilent = p->inSilent.data();
  ctx.outSilent = p->outSilent.data();
  ctx.inClosed = p->inClosed.data();
  ctx.in = ce != nullptr ? p->inLive.data() : p->inPtrs.data();
  ctx.numIn = static_cast<uint32_t>(p->inPtrs.size());
  ctx.out = p->outPtrs.data();
  ctx.numOut = static_cast<uint32_t>(p->outPtrs.size());
  ctx.params = p->params.data();
  ctx.numParams = static_cast<uint32_t>(p->params.size());
  // OP.4: voice units too. The VoiceEngine hands this context to its image as it is (PF.4b; it sets only `voices`)
  // in every block it is given, so the image's previous block is this packet's previous run, as for any other unit.
  ctx.paramsUnchanged = !p->paramsMoved && !p->paramsLent;
  p->paramsMoved = p->paramsLent = false;
  ctx.clipIn = clipLines ? ce->clipIn.data() : cfg_.clipIn;  // T5.4 (T6.2b: delayed)
  ctx.trackIn = trackIn.data();  // T6.7 / RT.2 (MT.1: this thread's)
  ctx.events = nullptr;
  ctx.voices = nullptr;
  ctx.tailsDone = false;
  ctx.dormant = false;
  ctx.pluginCache = old != nullptr;  // VP.4: the old image runs after this one: plugin slots keep their output
  ctx.pluginTwin = false;
  const dsp::ConvBlockScope convBlock(ctx.sampleTime);  // BR22.M: a convolver runs once per block
  if (old == nullptr) {  // PF.4b: no fade context to build (a ProcessContext is ~4 cache lines of stores)
    if (U.voices) {
      ctx.events = &U.eventBuf.list();
      U.voices->process(ctx, nullptr);
    } else {
      if (plainEvents) ctx.events = &U.eventBuf.list();
      p->image->process(ctx);
    }
  } else {
    for (const auto& [slot, param] : old->paramLinks) old->params[slot] = params_[param];
    ProcessContext fctx = ctx;
    fctx.in = ce != nullptr ? old->inLive.data() : old->inPtrs.data();
    fctx.numIn = static_cast<uint32_t>(old->inPtrs.size());
    fctx.out = old->fadePtrs.data();
    fctx.numOut = static_cast<uint32_t>(old->fadePtrs.size());
    fctx.params = old->params.data();
    fctx.numParams = static_cast<uint32_t>(old->params.size());
    fctx.paramsUnchanged = false;
    fctx.inSilent = nullptr;
    fctx.outSilent = nullptr;
    fctx.inClosed = nullptr;
    fctx.pluginCache = false;
    fctx.pluginTwin = true;  // VP.4: its plugin calls get the new image's output of this block (Q?-VP-f)
    if (U.voices) {
      ctx.events = &U.eventBuf.list();
      U.voices->process(ctx, &fctx);
    } else {
      if (plainEvents) ctx.events = fctx.events = &U.eventBuf.list();
      p->image->process(ctx);
      TapWriteMute mute;  // TMM.13-fix1 L3: only the incoming image writes analysis taps during the fade
      old->image->process(fctx);
    }
  }
  // T1.x-silence: the image's silence report. A bus is silent when every slot writing it was (never during a fade:
  // the faded bus is old + g·(new − old)).
  U.dormant = old == nullptr && ctx.dormant;
  U.tailsDone = old == nullptr && ctx.tailsDone;
  if (U.dormant)  // CP.7 (as it falls asleep: it is not run again before something wakes it)
    for (size_t k = 0; k < p->inStores.size(); ++k) {
      bool all = true;
      for (size_t i = 0; i < p->inStoreOf.size() && all; ++i) all = p->inStoreOf[i] != p->inStores[k] || p->inClosed[i] != 0;
      p->storeClosed[k] = all ? 1 : 0;
    }
  for (uint8_t& z : p->outStoreSilent) z = old == nullptr ? 1 : 0;
  for (size_t k = 0; k < p->outStoreOf.size(); ++k)
    if (p->outStoreOf[k] != graph::kNone && p->outSilent[k] == 0) p->outStoreSilent[p->outStoreOf[k]] = 0;
  for (size_t k = 0; k < p->outStores.size(); ++k) p->outStores[k]->silent = p->outStoreSilent[k] != 0;
  if (old == nullptr) return false;
  for (const Packet::FadeLane& l : p->fade) crossfade(l.bus, l.old, l.bus, frames, U.fadePos, U.fadeLen);
  ++U.stats.fadeBlocks;
  U.fadePos += frames;
  if (U.fadePos >= U.fadeLen) {  // the fade is over: the old image is no longer used
    U.fadeFrom = nullptr;
    if (U.voices) U.voices->attach(p->binding.get(), nullptr);
    U.retiredThrough.store(old->seq, std::memory_order_release);
  }
  return true;
}

// MT.1: takes the graphs the ring holds: the newest for the topology the audio thread runs (older ones, and ones of
// a topology it has left, are dropped: collect() frees them); one for a topology not switched to yet waits.
void ProjectProgram::adoptGraphs() noexcept {  // RT-safe
  for (;;) {
    if (graphPending_ == nullptr && !graphRing_.tryPop(graphPending_)) return;
    Graph* g = graphPending_;
    if (g->topoSeq > topo_->seq) return;
    if (g->topoSeq == topo_->seq && g->seq > graph_->seq) {
      graph_ = g;
      graphCurrent_.store(g->seq, std::memory_order_release);
      rankIn_ = 0;
      trial_.retrial(stats_.blocks, false);  // MT.5 (M2): a new graph is judged again
    }
    graphPending_ = nullptr;
  }
}

// M6 review M2 / MT.1: the block's history-copy budget, divided among the lines that copy, in plan order (what each
// line's copyStep then copies), and the stats of it. A line's share does not depend on the order the units run in.
void ProjectProgram::planCopies(uint32_t frames) noexcept {  // RT-safe
  if (comp_ == nullptr || !comp_->copying) return;
  uint64_t left = static_cast<uint64_t>(frames) * kCopyFloatsPerFrame, floats = 0;
  bool any = false;
  for (const Compensation::Entry& e : comp_->entries) {
    const bool runs = e.unit->cur != nullptr || e.unit->next != nullptr;  // (its lines run only with an image)
    for (const Compensation::Line& l : e.lines) {
      DelayLine& L = *l.line;
      if (L.copySrc == nullptr) continue;
      any = true;
      L.copyQuota = 0;
      if (!runs || !L.copySrc->active) continue;
      const uint32_t rest = L.copySrc->size - L.copyDone;
      const uint64_t budget = left / std::max<uint16_t>(L.width, 1);
      L.copyQuota = static_cast<uint32_t>(std::min<uint64_t>(rest, std::max<uint64_t>(2ull * frames, budget)));
      const uint64_t f = static_cast<uint64_t>(L.copyQuota) * L.width;
      left -= std::min(left, f);
      floats += f;
    }
  }
  stats_.lineCopyFloats += floats;
  stats_.lineCopyBlockMax = std::max(stats_.lineCopyBlockMax, floats);
  if (!any) comp_->copying = false;
}

// MT.1: the serial part of an image block before the graph runs (see the header's "Parallel units").
void ProjectProgram::preamble(uint32_t n, int64_t time) noexcept {  // RT-safe
  if (understudies_.load(std::memory_order_acquire) != 0) stepUnderstudies(n);  // AF.2
  if (cfg_.hook.fn != nullptr) cfg_.hook.fn(cfg_.hook.user, time, n, transport_, std::span<float>(params_, numParams_));
  // L1: this block's param generation (a hook without a counter may have written anything: a new generation).
  const uint64_t hookWrites =
      cfg_.hook.fn == nullptr ? 0 : cfg_.hook.paramWrites != nullptr ? *cfg_.hook.paramWrites : ++hookGen_;
  blockGen_ = paramGen_ + hookWrites;
  maybeSwitchTopology();
  if (graphPending_ != nullptr || !graphRing_.emptyApprox()) adoptGraphs();  // MT.1
  if (compPending_ != nullptr || !compRing_.emptyApprox()) maybeSwitchCompensation();  // T6.2
  unitCtx_.frames = n;  // PF.4b: what every unit's context shares this block (runUnit sets the rest)
  unitCtx_.sampleRate = cfg_.sampleRate;
  unitCtx_.sampleTime = time;
  unitCtx_.transport = transport_;
  unitCtx_.numClipSlots = cfg_.clipIn != nullptr ? cfg_.numClipSlots : 0u;
  unitCtx_.numTrackIn = static_cast<uint32_t>(trackIn_.size());
  ++blockStamp_;
  blockFrames_ = n;
  blockTime_ = time;
  meterGenBlock_ = meterGen_.load(std::memory_order_acquire);
  Topology& t = *topo_;
  for (size_t i = 0; i < t.order.size(); ++i) {
    if (t.alive[i].load(std::memory_order_relaxed) == 0) continue;
    const Slot& s = t.order[i];
    if (s.zombie) {
      // Its readers' state as of the last block: they run after it (an edge), so this is what the serial loop saw.
      bool ready = true;
      for (const auto& [r, seq] : s.waitFor) ready &= r->stats.sequence >= seq && r->fadeFrom == nullptr;
      if (ready) {  // its readers no longer run an image that reads it
        for (float* ch : s.own) std::memset(ch, 0, sizeof(float) * stride_);
        t.alive[i].store(0, std::memory_order_release);
        continue;
      }
      ++stats_.zombieRuns;
    }
    // At most one packet per unit (none while it fades, none whose graph is not running yet); its task installs it.
    Unit& U = *s.unit;
    if (U.fadeFrom == nullptr && U.next == nullptr)
      if (Packet** f = U.ring.front(); f != nullptr && (*f)->graphSeq <= graph_->seq) {
        U.next = *f;
        U.ring.popFront();
        if (U.next->paramsNeeded > numParams_) adoptProjectParams();  // M4: links reserved after the block's check
      }
  }
  planCopies(n);
  if (cfg_.clipTasks.slot != nullptr)  // MT.6: the clip slots no task of this graph renders
    cfg_.clipTasks.rest(cfg_.clipTasks.user, graph_->clipMask.data(), static_cast<uint32_t>(graph_->clipMask.size()));
  // The schedule: on the pool only while the measured work outside the critical path pays for the dispatch.
  const uint32_t tasks = graph_->tasks.numTasks;
  const bool pool = workers_ != nullptr && workers_->threads() > 1 && tasks > 1 && tasks <= workers_->maxTasks();
  // AF.0: every cost and wall time is per frame. A block under half the usual length (a device buffer's remainder) is
  // mostly the graph's fixed work, so it measures nothing: the next one does.
  meanFrames_ += (static_cast<float>(n) - meanFrames_) * (meanFrames_ == 0.0f ? 1.0f : 0.125f);
  shortBlock_ = 2.0f * static_cast<float>(n) < meanFrames_;
  measureDue_ = measureDue_ || stats_.blocks % kMeasureEvery == 0;
  measureFresh_ = pool && measureNow_ && !shortBlock_;  // MT.5 (M5): a load jump's measurement replaces the costs
  measure_ = (measureDue_ || measureNow_) && !shortBlock_;
  if (!shortBlock_) measureNow_ = measureDue_ = false;
  poolable_ = pool;
  if (!pool) {
    parallel_ = gate_ = false;
    if (rankIn_ == 0) {  // AF.1: the costs are told without a pool too
      sumCosts();
      rankIn_ = kRankEvery;
    }
    --rankIn_;
    return;
  }
  if (rankIn_ == 0 || !graph_->ranked) {
    Graph& g = *graph_;
    sumCosts();
    const auto [total, critical] = g.tasks.rank(g.cost);
    g.total = total;
    g.critical = critical;
    // The threads the block can use (MT.0 §5 asks for the P where the list-scheduled makespan stops improving by
    // 10 %; total / critical path is that bound for a graph of independent chains, and costs nothing to compute).
    const uint32_t threads = workers_->threads();
    g.want = critical == 0 ? threads : std::clamp<uint32_t>(static_cast<uint32_t>((total + critical - 1) / critical), 2u, threads);
    g.ranked = true;
    rankIn_ = kRankEvery;
  }
  --rankIn_;
  // MT.0 §5: parallel only when the work pays for the sync: total ≥ the threshold and a critical path ≤ 60 % of it, or the
  // work outside it over the threshold by itself (ParallelGate::worth: one unit of 65 % leaves 35 % to win)
  // (hysteresis: once parallel, it stays while the total is above half the threshold). Threshold 0: always (tests).
  const Graph& g = *graph_;
  if (parallelMinTicks_ == 0) {
    parallel_ = true;
    return;
  }
  // The dispatch costs the same whatever a block's length: the threshold is a block's work, spread over the usual length
  // (not this block's: a remainder would close the gate every time).
  const uint64_t least = minCost();
  trial_.load(g.total, deadline_ ? static_cast<uint64_t>(ticksPerFrame_ * (1u << kCostShift)) : 0u);
  const uint64_t need = gate_ ? least / 2 : least;
  gate_ = g.total >= need && ParallelGate::worth(g.total, g.critical, need) &&
          trial_.loaded(g.total, loadCost(cfg_.parallelLoadPercent),
                        loadCost(std::min(cfg_.parallelReleasePercent, cfg_.parallelLoadPercent)));
  // MT.1b: the estimate's costs come from whichever path measured them (cold on the pool), so it is only the gate: the
  // measured wall times decide (ParallelGate: trials, re-trials, the overrun guard).
  parallel_ = trial_.decide(stats_.blocks, gate_);
}

// AF.1: the tasks' measured costs into Graph::cost, per unit and in total to the readers (readCosts, stats). Every
// kRankEvery blocks, in the preamble: no task runs.
void ProjectProgram::sumCosts() noexcept {  // RT-safe
  const Topology& t = *topo_;
  Graph& g = *graph_;
  uint64_t total = 0;
  if (g.clipBase != 0) total = g.cost[0] = eventsCost_;
  pubEvents_.store(total, std::memory_order_relaxed);
  for (uint32_t k = 0; k < t.order.size(); ++k) {  // (a dead zombie's unit may be freed: not read)
    const bool alive = t.alive[k].load(std::memory_order_relaxed) != 0;
    const uint64_t c = g.cost[g.unitBase + k] = alive ? t.order[k].unit->cost : 0u;
    if (alive) t.order[k].unit->pubCost.store(c, std::memory_order_relaxed);
    total += c;
  }
  for (uint32_t j = 0; j < g.clipSlot.size(); ++j) {  // MT.6
    const uint64_t c = g.cost[g.clipBase + j] = clipCost_[g.clipSlot[j]];
    const uint32_t k = g.clipOwner[j];
    if (k < t.order.size() && t.alive[k].load(std::memory_order_relaxed) != 0) {
      std::atomic<uint64_t>& p = t.order[k].unit->pubCost;  // (this thread is its one writer)
      p.store(p.load(std::memory_order_relaxed) + c, std::memory_order_relaxed);
    }
    total += c;
  }
  stats_.graphTicksPerFrame = static_cast<double>(total) / static_cast<double>(1u << kCostShift);
  pubBlocks_.store(stats_.blocks, std::memory_order_relaxed);
}

void ProjectProgram::readCosts(Costs& out) const {
  std::lock_guard lock(mutex_);
  const double percent = 100.0 * cfg_.sampleRate / (tscFrequencyHz() * static_cast<double>(1u << kCostShift));
  out.units.resize(units_.size());
  for (size_t u = 0; u < units_.size(); ++u)
    out.units[u] = static_cast<float>(percent * static_cast<double>(units_[u]->pubCost.load(std::memory_order_relaxed)));
  out.events = static_cast<float>(percent * static_cast<double>(pubEvents_.load(std::memory_order_relaxed)));
  out.blocks = pubBlocks_.load(std::memory_order_relaxed);
}

// MT.1b / MT.5: the graph's wall time of this block (`ticks`), on the pool or serial, to the gate (see
// pq/engine/parallel_gate.h); a load jump re-measures the costs in the next block and ranks right after it.
void ProjectProgram::judgeTrial(uint64_t ticks, uint32_t frames) noexcept {  // RT-safe
  if (!poolable_ || parallelMinTicks_ == 0 || shortBlock_) return;
  const auto budget = static_cast<uint64_t>(ticksPerFrame_ * (1u << kCostShift));
  if (trial_.judge(stats_.blocks, (ticks << kCostShift) / frames, budget, gate_,
                   std::max(minCost(), loadCost(cfg_.parallelLoadPercent)))) {
    measureNow_ = true;
    rankIn_ = 1;  // (the next block measures; the one after it ranks with those costs)
  }
  const ParallelGate::Stats& gs = trial_.stats();
  stats_.parallelTrials = gs.trials;
  stats_.parallelLosses = gs.losses;
  stats_.parallelLate = gs.late;
  stats_.parallelBackoffs = gs.backoffs;
  stats_.parallelRetrials = gs.retrials;
}

// MT.1: the events task (task 0): every voice unit's note events of the block, in run order, on one thread — the
// event sources share the engine's audition list, live input and note-stage retire ring (Engine::onSlot), so they
// are one task, not one per unit. Only units that run an image this block pull theirs (as the serial loop did).
void ProjectProgram::gatherEvents() noexcept {  // RT-safe
  const Topology& t = *topo_;
  for (size_t i = 0; i < t.order.size(); ++i)
    if (t.alive[i].load(std::memory_order_relaxed) != 0) gatherUnitEvents(*t.order[i].unit, t.order[i]);
}

// One unit's note events of the block (the events task, or MT.6 with slotEvents: the unit's own task, first).
void ProjectProgram::gatherUnitEvents(Unit& U, const Slot& s) noexcept {  // RT-safe
  if (s.events.fn == nullptr || (!U.voices && U.cfg.eventSlot == kNoSlot) || (U.cur == nullptr && U.next == nullptr)) return;
  U.eventBuf.clear();
  if (U.endVoices) [[unlikely]] {  // AF.2: first, so the block's own note-ons still start
    U.endVoices = false;
    NoteEvent all;
    all.kind = NoteEventKind::AllSoundOff;
    U.eventBuf.push(all);
  }
  s.events.fn(s.events.user, blockTime_, blockFrames_, U.eventBuf);
}

// A metered bus's levels of the block (its producer's task, right after the unit ran).
void ProjectProgram::meter(BusStore& b, uint32_t n) noexcept {  // RT-safe
  const uint32_t gen = meterGenBlock_;
  if (b.seenGen != gen) {
    b.seenGen = gen;
    b.accPeak[0] = b.accPeak[1] = 0.0f;
    b.accSq[0] = b.accSq[1] = 0.0;
    b.accN = 0;
  }
  const uint16_t ch = std::min<uint16_t>(b.width, 2);
  b.accN += n;
  // OP.4: a silent bus (exactly ±0: an idle unit zeroed it, or its image reported it) adds nothing to the peak or the
  // sum of squares, so it is not scanned; and once zeros are published for a window that held nothing else, it is not
  // published again either (64 silent tracks: a fifth to a third of the engine's block). What a reader sees is
  // unchanged: the window's levels with the silent blocks counted in accN, the decay of a window that still holds
  // signal, zeros after it.
  if (b.silent) {
    if (b.zeroPublished) return;
  } else {
    bool finite = true;
    for (uint16_t c = 0; c < ch; ++c) finite &= levelOf(b.channel(c), n, b.accPeak[c], b.accSq[c]);
    if (!finite) [[unlikely]]  // SW.B4: which track went non-finite (the app's status line names it)
      b.pubNonFinite.store(b.pubNonFinite.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    b.zeroPublished = false;
  }
  const double inv = 1.0 / static_cast<double>(b.accN);
  for (uint16_t c = 0; c < ch; ++c) {
    b.pubPeak[c].store(b.accPeak[c], std::memory_order_relaxed);
    b.pubMs[c].store(static_cast<float>(b.accSq[c] * inv), std::memory_order_relaxed);
  }
  if (b.silent && n > 0)
    b.zeroPublished = b.accPeak[0] == 0.0f && b.accPeak[1] == 0.0f && b.accSq[0] == 0.0 && b.accSq[1] == 0.0;
}

// MT.1: one task of the graph, on any thread (worker `w`: its context and track-input table).
void ProjectProgram::runTask(uint32_t task, uint32_t w) noexcept {  // RT-safe
  const uint64_t t0 = measure_ ? readTsc() : 0;
  auto ewma = [&](uint64_t& c) noexcept {
    const uint64_t d = ((readTsc() - t0) << kCostShift) / blockFrames_;
    c = c == 0 || measureFresh_ ? d : c - c / 4 + d / 4;
  };
  const Graph& g = *graph_;
  if (task < g.clipBase) {
    gatherEvents();
    if (measure_) ewma(eventsCost_);
    return;
  }
  if (task < g.unitBase) {  // MT.6: a clip slot
    const uint32_t slot = g.clipSlot[task - g.clipBase];
    cfg_.clipTasks.slot(cfg_.clipTasks.user, slot, w);
    if (measure_) ewma(clipCost_[slot]);
    return;
  }
  const Topology& t = *topo_;
  const uint32_t k = task - g.unitBase;
  for (const uint32_t c : g.inlineClips[k]) cfg_.clipTasks.slot(cfg_.clipTasks.user, c, w);  // MT.6 (even a dead zombie's)
  if (t.alive[k].load(std::memory_order_relaxed) == 0) return;  // (decided by the preamble)
  const Slot& s = t.order[k];
  Unit& U = *s.unit;
  WorkerLocal& L = *locals_[w];
  if (cfg_.slotEvents) gatherUnitEvents(U, s);  // MT.6 (Q318)
  Understudy* const us = U.understudy.load(std::memory_order_acquire);  // AF.2
  if (us == nullptr || us->phase == SleepPhase::Live ? runUnit(U, s, blockFrames_, blockTime_, L)
                                                     : runUnderstudy(U, s, *us, blockFrames_, blockTime_, L)) {
    if (parallel_) std::atomic_ref<uint32_t>(fadingNow_).fetch_add(1, std::memory_order_relaxed);
    else ++fadingNow_;
  }
  clearTrackIn(U, *L.trackIn);  // RT.2
  for (BusStore* b : s.metered) meter(*b, blockFrames_);
  if (measure_) ewma(U.cost);
}

bool ProjectProgram::busValuesNeedSubBlocks(bool stagesBusy) noexcept {  // RT-safe
  if (!topo_->values.empty() && (stagesBusy || valuesMoved_)) return true;
  if (topoPending_ != nullptr) return !topoPending_->values.empty();
  Topology* const* next = topoRing_.front();
  return next != nullptr && !(*next)->values.empty();
}

void ProjectProgram::process(const AudioBlock& block) noexcept {  // RT-safe
  if (pendingParams_.load(std::memory_order_relaxed) != nullptr) adoptProjectParams();  // M4: a grown param block
  const uint32_t maxBlock = cfg_.maxBlockFrames;
  const uint32_t numOut = std::min(cfg_.numOut, block.numOut);
  blockIn_ = block.numIn != 0 ? block.in : nullptr;  // T6.7: the tracks' inputs
  blockNumIn_ = blockIn_ != nullptr ? block.numIn : 0u;
  if (cfg_.views != nullptr) {  // BR22.F
    const uint32_t a = cfg_.views->arrivals();
    viewArrived_ = a != seenArrivals_;
    seenArrivals_ = a;
  }
  for (uint32_t off = 0; off < block.frames; off += maxBlock) {
    const uint32_t n = std::min(maxBlock, block.frames - off);
    const int64_t time = block.frameTime + off;
    blockInOff_ = off;
    preamble(n, time);
    // The graph: in task order on this thread, or on the pool (MT.1).
    fadingNow_ = 0;
    const uint64_t g0 = poolable_ ? readTsc() : 0;
    if (parallel_) {
      workers_->run(graph_->tasks, {&ProjectProgram::onTask, this}, graph_->want, off + n < block.frames);
    } else {
      const uint32_t tasks = graph_->tasks.numTasks;
      for (uint32_t k = 0; k < tasks; ++k) runTask(k, 0);
    }
    if (poolable_) judgeTrial(readTsc() - g0, n);
    if (cfg_.clipTasks.finish != nullptr) cfg_.clipTasks.finish(cfg_.clipTasks.user);  // MT.6
    Topology& t = *topo_;
    if (cfg_.afterUnits.fn != nullptr) cfg_.afterUnits.fn(cfg_.afterUnits.user, time, n);  // RT.2: the recorder
    const SourceTaps* const looked = writeSourceTaps(n);  // VS.1
    for (const CaptureTap& tap : capture_) {  // EX.1: offline bus capture
      BusStore* b = tap.bus < t.stores.size() ? t.stores[tap.bus].get() : nullptr;
      for (uint16_t c = 0; c < tap.width; ++c) {
        float* dst = tap.dst[c] + captureAt_ + off;
        if (b != nullptr && c < b->width) std::memcpy(dst, b->channel(c), sizeof(float) * n);
        else std::memset(dst, 0, sizeof(float) * n);
      }
    }
    if (n > 0) {  // AP.2b: the bus values the note stages read at the next block
      bool moved = false;  // (as bits: a NaN that stays NaN is no move)
      for (const auto& [bp, i] : t.values) {
        const float v = bp->channel(0)[n - 1];
        moved |= std::bit_cast<uint32_t>(v) != std::bit_cast<uint32_t>(busValues_[i]);
        busValues_[i] = v;
      }
      valuesMoved_ = moved;
    }
    for (uint32_t c = 0; c < numOut; ++c) {
      float* dst = block.out[c] + off;
      BusStore* ob = t.output;
      if (ob == nullptr || (ob->width > 1 && c >= ob->width)) {
        std::memset(dst, 0, sizeof(float) * n);
        continue;
      }
      std::memcpy(dst, ob->channel(ob->width == 1 ? uint16_t{0} : static_cast<uint16_t>(c)), sizeof(float) * n);
    }
    if ((looked != nullptr && looked->solo != nullptr) || addedStep_.busy()) [[unlikely]] playAdded(looked, block, off, n, numOut);  // VS.52
    ++stats_.blocks;
    if (parallel_) ++stats_.parallelBlocks;
    if (fadingNow_ > 0) ++stats_.fadeBlocks;
    stats_.maxFadingUnits = std::max(stats_.maxFadingUnits, fadingNow_);
    if (cfg_.hook.fn == nullptr && transport_.playing) {
      transport_.beat += static_cast<double>(n) * transport_.beatsPerFrame;
      transport_.songSample += n;  // SW.1
    }
    lastFrames_ = n;
  }
  quiet_ = computeQuiet() && !addedHides_;  // before quiescent(): see computeQuiet
  reclaimer_.quiescent(reader_);
}

}  // namespace pq::engine

#include "project_understudy.inl"
