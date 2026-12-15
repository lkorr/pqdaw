// DR.3: the Drum Sequencer note stage (pq/engine/drum_seq.h).
#include "pq/engine/drum_seq.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <iterator>
#include <type_traits>

#include "pq/core/time_warp.h"

namespace pq::engine {

namespace {

constexpr uint32_t kQueue = 2 * kDrumMaxEvents;  // what is left of the running bar + the next one
constexpr uint32_t kOffs = 128;                  // note-offs waiting (a ring; full: the oldest goes at once)
constexpr Ticks kSixteenth = kTicksPerWhole / 16;
constexpr uint32_t kSaltGrouping = 29;           // GL.6: Vary's draw

DrumGroups toDrumGroups(const MeterGrouping& m) noexcept {
  DrumGroups g;
  g.size.fill(0);
  g.count = std::min(m.count, kDrumMaxBeats);
  for (int32_t i = 0; i < g.count; ++i) g.size[static_cast<size_t>(i)] = m.size[static_cast<size_t>(i)];
  return g;
}

int64_t floorDiv(int64_t a, int64_t b) noexcept {
  const int64_t q = a / b;
  return (a % b != 0 && ((a < 0) != (b < 0))) ? q - 1 : q;
}
int64_t roundSample(double s) noexcept { return static_cast<int64_t>(std::floor(s + 0.5)); }

}  // namespace

// ---- The kit ------------------------------------------------------------------------------------------------------------
DrumKitShape DrumSeqKit::shape() const noexcept {  // RT-safe
  DrumKitShape s;
  for (int32_t r = 0; r < kDrumRoleCount; ++r)
    if (r != static_cast<int32_t>(DrumRole::Tom) && key[static_cast<size_t>(r)] >= 0) s.set(static_cast<DrumRole>(r));
  if (toms > 0) s.set(DrumRole::Tom);
  s.toms = toms;
  return s;
}

int16_t DrumSeqKit::keyOf(const DrumEvent& e) const noexcept {  // RT-safe
  if (e.role == DrumRole::Tom) {
    if (toms == 0) return -1;
    return tomKey[std::min<size_t>(e.tomIndex, std::min<size_t>(toms, kDrumSeqMaxToms) - 1u)];
  }
  const auto r = static_cast<size_t>(e.role);
  return r < key.size() ? key[r] : static_cast<int16_t>(-1);
}

bool DrumSeqKit::empty() const noexcept {  // RT-safe
  if (toms > 0) return false;
  for (const int16_t k : key)
    if (k >= 0) return false;
  return true;
}

// ---- Params, cycles -----------------------------------------------------------------------------------------------------
void setDrumSeqStageParam(DrumSeqParams& p, DrumSeqParamId id, float value) noexcept {  // RT-safe
  if (id == DrumSeqParamId::Grouping) {
    p.grouping = std::isfinite(value) ? std::clamp(static_cast<int32_t>(std::lround(value)), 0, kDrumGroupingValues - 1) : kDrumGroupingAuto;
    return;
  }
  if (id >= DrumSeqParamId::FollowKick && id <= DrumSeqParamId::FollowLast) {  // GL.1
    const auto r = static_cast<size_t>(static_cast<uint16_t>(id) - static_cast<uint16_t>(DrumSeqParamId::FollowKick));
    p.follow[r] = std::isfinite(value)
                      ? static_cast<WarpFollow>(std::clamp(static_cast<int32_t>(std::lround(value)), 0, kWarpFollowCount - 1))
                      : drumDefaultFollow(static_cast<DrumRole>(r));
    return;
  }
  if (const int32_t r = drumRoleOf(id, DrumSeqParamId::LevelKick); r >= 0) {  // DS.2
    p.level[static_cast<size_t>(r)] = std::isfinite(value) ? std::clamp(value, 0.0f, kDrumLevelMax) : 1.0f;
    return;
  }
  if (const int32_t r = drumRoleOf(id, DrumSeqParamId::NudgeKick); r >= 0) {
    p.nudgeMs[static_cast<size_t>(r)] = std::isfinite(value) ? std::clamp(value, -kDrumNudgeMaxMs, kDrumNudgeMaxMs) : 0.0f;
    return;
  }
  // DS.4: the pitch rows
  const auto cents = [&](float lo, float hi) { return std::isfinite(value) ? std::clamp(value, lo, hi) : 0.0f; };
  if (const int32_t r = drumRoleOf(id, DrumSeqParamId::PitchKick); r >= 0) {
    p.pitchCents[static_cast<size_t>(r)] = cents(-kDrumPitchMaxCents, kDrumPitchMaxCents);
    return;
  }
  if (const int32_t r = drumRoleOf(id, DrumSeqParamId::PitchVarKick); r >= 0) {
    p.pitchVar[static_cast<size_t>(r)] = cents(0.0f, kDrumPitchVarMaxCents);
    return;
  }
  if (const int32_t r = drumRoleOf(id, DrumSeqParamId::FillPitchKick); r >= 0) {
    p.fillCents[static_cast<size_t>(r)] = cents(-kDrumPitchMaxCents, kDrumPitchMaxCents);
    return;
  }
  if (const int32_t r = drumRoleOf(id, DrumSeqParamId::BendKick); r >= 0) {
    p.bendCents[static_cast<size_t>(r)] = cents(-kDrumPitchMaxCents, kDrumPitchMaxCents);
    return;
  }
  if (const int32_t r = drumRoleOf(id, DrumSeqParamId::BendMsKick); r >= 0) {
    p.bendMs[static_cast<size_t>(r)] = std::isfinite(value) ? std::clamp(value, kDrumBendMinMs, kDrumBendMaxMs) : kDrumBendDefMs;
    return;
  }
  setDrumSeqParam(p.pattern, id, value);
}

int32_t drumFrameBeats(int64_t numerator) noexcept {  // RT-safe
  int64_t b = std::max<int64_t>(numerator, 1);
  while (b > kDrumMaxBeats && b % 2 == 0) b /= 2;
  return static_cast<int32_t>(std::min<int64_t>(b, kDrumMaxBeats));
}

bool drumFrameBeatsCapped(int64_t numerator) noexcept {  // RT-safe
  int64_t b = std::max<int64_t>(numerator, 1);
  while (b > kDrumMaxBeats && b % 2 == 0) b /= 2;
  return b > kDrumMaxBeats;
}

int32_t drumGroupingIndex(int32_t grouping, int32_t count, bool inner, bool compound, int32_t seed, int32_t phrase) noexcept {  // RT-safe
  const int32_t items = groupingCount(count);
  const int32_t def = groupingDefault(count, inner, compound);
  if (grouping == kDrumGroupingVary) {
    // The convention on even phrases, another item of the list on odd ones (a different one by the Seed and phrase):
    // the grouping changes at every phrase boundary.
    if (items <= 1 || phrase % 2 == 0) return def;
    const uint32_t h = drumHash(seed, phrase, count, inner ? 1 : 0, kSaltGrouping);
    return (def + 1 + static_cast<int32_t>(h % static_cast<uint32_t>(items - 1))) % items;
  }
  const int32_t item = grouping - kDrumGroupingFirstItem;
  if (!inner && item >= 0 && item < items) return item;
  return def;
}

DrumGroups drumGroupsOf(int32_t beats, int32_t index) noexcept {  // RT-safe
  if (beats < 1 || beats > kDrumMaxBeats) return autoDrumGroups(beats);
  return toDrumGroups(grouping(beats, index));
}

double drumStepTick(const DrumCycleShape& shape, const TimeWarp& warp, Ticks q) noexcept {  // RT-safe
  return shape.straight ? static_cast<double>(q) : drumPlayedTick(warp, q);
}

float drumKeyHz(int32_t key) noexcept {  // RT-safe
  return static_cast<float>(440.0 * std::exp2((static_cast<double>(key) - 69.0) / 12.0));
}

float drumNoteCents(const DrumSeqParams& p, DrumRole role, int32_t index, float fillAt, int32_t barInPhrase,
                    int32_t seed) noexcept {  // RT-safe
  constexpr uint32_t kSaltPitch = 31;  // (drum_pattern.cpp's salts end below it)
  const auto r = static_cast<size_t>(role);
  if (r >= static_cast<size_t>(kDrumRoleCount)) return 0.0f;
  float c = p.pitchCents[r];
  if (p.pitchVar[r] > 0.0f) {  // uniform in ± the variation, the same for the same seed, bar and note
    const double u = drumHash(seed, barInPhrase, static_cast<uint32_t>(r), index, kSaltPitch) / 4294967296.0;
    c += static_cast<float>((2.0 * u - 1.0) * static_cast<double>(p.pitchVar[r]));
  }
  if (fillAt >= 0.0f && p.fillCents[r] != 0.0f) c += std::clamp(fillAt, 0.0f, 1.0f) * p.fillCents[r];
  return c;
}

double drumPlayedTick(const TimeWarp& w, Ticks q) noexcept {  // RT-safe
  if (w.identity()) return static_cast<double>(q);
  WarpCursor cur;
  const WarpSegment g = w.segmentAtY(w.fwd(q, cur), cur);
  return static_cast<double>(g.y0) + static_cast<double>(q - g.x0) * static_cast<double>(g.dy) / static_cast<double>(g.dx);
}

DrumFrame drumSeqFrame(int32_t beats, int32_t sub, bool compound, int32_t steps, const DrumSeqParams& params,
                       int32_t barInPhrase, double barMs) noexcept {  // RT-safe
  DrumFrame frame;
  frame.beats = beats;
  // GL.6: the groups from the grouping table (drum_seq.h "Grouping"); an unequal one is an additive metre
  const int32_t phraseBars = std::max(params.pattern.phrase, 1);
  const int32_t phrase = barInPhrase >= 0 ? barInPhrase / phraseBars : (barInPhrase - phraseBars + 1) / phraseBars;
  const int32_t seed = params.pattern.seed;
  frame.groups = drumGroupsOf(beats, drumGroupingIndex(params.grouping, beats, false, compound, seed, phrase));
  bool equal = true;
  for (int32_t k = 1; k < frame.groups.count; ++k) equal = equal && frame.groups.size[static_cast<size_t>(k)] == frame.groups.size[0];
  frame.accent = equal ? DrumAccent::Lattice : DrumAccent::Starts;
  if (sub > 1 && steps == beats * sub) {
    frame.sub = sub;
    const int32_t inner = params.grouping == kDrumGroupingVary ? kDrumGroupingVary : kDrumGroupingAuto;
    frame.subGroups = toDrumGroups(grouping(sub, drumGroupingIndex(inner, sub, true, false, seed, phrase)));
  }
  frame.barMs = barMs;
  return frame;
}

bool drumSeqBar(const DrumCycleShape& shape, const double* stepAt, double barMs, const DrumSeqParams& params,
                float gateVelocity, const DrumSeqKit& kit, int32_t barInPhrase, DrumCarry& carry, DrumFigure& fig,
                DrumBar& out) noexcept {  // RT-safe
  out.count = 0;
  const int32_t n = std::clamp(shape.n, 1, kDrumMaxSteps);
  const double t0 = stepAt[0], t1 = stepAt[static_cast<size_t>(n)];
  if (kit.empty() || !(t1 > t0)) return false;
  fig.n = n;
  for (int32_t k = 0; k < n; ++k) {
    const auto i = static_cast<size_t>(k);
    fig.phase[i] = (stepAt[i] - t0) / (t1 - t0);
    fig.cls[i] = shape.cls[i];
    fig.amp[i] = 1.0f;
  }
  const DrumFrame frame = drumSeqFrame(shape.beats, shape.sub, shape.compound, n, params, barInPhrase, barMs);
  DrumParams dp = params.pattern;
  dp.gate = std::isfinite(gateVelocity) ? std::max(gateVelocity, 0.0f) / kDrumGateFullVelocity : 1.0f;
  drumBar(fig, frame, dp, kit.shape(), barInPhrase, carry, out);
  return true;
}

void drumStraightCycle(Ticks start, Ticks length, int32_t beats, DrumCycleShape& out) noexcept {  // RT-safe
  out.start = start;
  out.length = std::max<Ticks>(length, 1);
  out.beats = beats;
  out.straight = true;
  out.compound = out.capped = false;
  out.sub = 1;
  const int64_t n = std::clamp<int64_t>((out.length + kSixteenth / 2) / kSixteenth, 1, std::min<int64_t>(kDrumMaxSteps, out.length));
  out.n = static_cast<int32_t>(n);
  for (int64_t k = 0; k < n; ++k) {
    out.src[static_cast<size_t>(k)] = k * out.length / n;
    out.cls[static_cast<size_t>(k)] = 0;
  }
}

void drumCycleAt(const DrumSeqImage& image, const TimeSigMap* signatures, Ticks tick, DrumCycleShape& out) noexcept {  // RT-safe
  Ticks bar0 = 0, barLen = kTicksPerWhole;
  int64_t numerator = 4;
  bool compound = false;
  if (signatures != nullptr) {
    const int64_t bar = signatures->ticksToBarBeat(tick).bar;
    const TimeSignature sig = signatures->signatureAtBar(bar);
    bar0 = signatures->barToTicks(bar);
    barLen = std::max<Ticks>(ticksPerBar(sig), 1);
    numerator = sig.numerator;
    compound = sig.denominator == 8 && sig.numerator % 3 == 0;  // 6/8, 9/8, 12/8: beats in threes
  } else {
    bar0 = floorDiv(tick, barLen) * barLen;
  }
  const DrumSeqSection* sec = nullptr;
  for (const DrumSeqSection& s : image.sections)
    if (bar0 >= s.start && bar0 < s.end) {
      sec = &s;
      break;
    }
  if (sec != nullptr && sec->n >= 1 && sec->n <= kDrumMaxSteps && sec->period >= 1) {
    const Ticks into = (bar0 - sec->start) % sec->period;
    if (barLen % sec->period == 0 && into == 0) {  // the periods tiled over the bar
      const int64_t reps = barLen / sec->period;
      if (reps * sec->n <= kDrumMaxSteps) {
        // GL.6: the section's beats (N per period), not the signature's
        const int64_t beats = sec->beats > 0 ? reps * sec->beats : numerator;
        out.start = bar0;
        out.length = barLen;
        out.beats = drumFrameBeats(beats);
        out.straight = false;
        out.compound = compound;
        out.capped = drumFrameBeatsCapped(beats);
        out.sub = sec->beats > 0 && out.beats == beats ? std::max(sec->sub, 1) : 1;
        out.n = static_cast<int32_t>(reps * sec->n);
        for (int64_t r = 0; r < reps; ++r)
          for (int32_t k = 0; k < sec->n; ++k) {
            const auto i = static_cast<size_t>(r * sec->n + k);
            out.src[i] = r * sec->period + sec->src[static_cast<size_t>(k)];
            out.cls[i] = sec->cls[static_cast<size_t>(k)];
          }
        return;
      }
    } else if (sec->period % barLen == 0 && into % barLen == 0) {  // the period is k bars: the cycle is the period
      const int64_t beats = sec->beats > 0 ? sec->beats : numerator * (sec->period / barLen);  // GL.6: the section's N over its k bars
      {
        out.start = bar0 - into;
        out.length = sec->period;
        out.beats = drumFrameBeats(beats);
        out.straight = false;
        out.compound = compound;
        out.capped = drumFrameBeatsCapped(beats);
        out.sub = sec->beats > 0 && out.beats == beats ? std::max(sec->sub, 1) : 1;
        out.n = sec->n;
        for (int32_t i = 0; i < sec->n; ++i) {
          out.src[static_cast<size_t>(i)] = sec->src[static_cast<size_t>(i)];
          out.cls[static_cast<size_t>(i)] = sec->cls[static_cast<size_t>(i)];
        }
        return;
      }
    }
  }
  drumStraightCycle(bar0, barLen, drumFrameBeats(numerator), out);
  out.compound = compound;
  out.capped = drumFrameBeatsCapped(numerator);
}

// ---- The stage ----------------------------------------------------------------------------------------------------------
struct DrumSeqStage::State {
  struct Entry {
    int64_t at = 0;        // the clock sample it sounds at (song sample / free sample)
    float velocity = 0.0f;
    float phase = 0.0f;    // its step's place in the cycle (the status)
    float frac = 0.0f;     // where it sits between its time step and the next (0: on the step)
    float offsetMs = 0.0f; // humanise + flam, added to that time
    int16_t key = -1;
    int16_t step = -1;     // −1: an ornament
    int16_t timeStep = 0;  // the step its time is counted from (its own; an ornament's: the step it sits in)
    int32_t bar = 0;       // its bar of the phrase, counted on from the gate's start (so: which cycle it is of)
    WarpFollow follow = WarpFollow::Both;  // GL.1: the groove layers its drum follows (which step times it reads)
    float cents = 0.0f;      // DS.4: its pitch from the pad's key (drumNoteCents)
    float bendCents = 0.0f;  // DS.4: the glide after its start (0: none) and its time
    float bendMs = 0.0f;
  };
  struct Cycle {
    bool valid = false;
    Ticks start = 0, length = 0;  // song clock: written ticks
    int32_t n = 0;                // its steps
    int64_t s0 = 0, s1 = 0;       // clock samples [s0, s1)
    double begin = 0.0, end = 0.0;  // its real-valued start / end (the free clock's: its span when built again)
    int32_t phraseBar = 0;
    DrumCarry carryIn, carryOut;
  };
  struct Off {
    int64_t time = 0;  // engine sample time
    uint32_t id = 0;   // 0: already sent
    int16_t key = -1;
  };
  // DF.1: a note handed out of the queue — what a live rebuild must not play again (one record per note-on of the
  // running cycle and the one built ahead; `used`: the rebuild that matched it last).
  struct Fired {
    int32_t bar = 0;
    int16_t key = -1, step = -1, timeStep = 0;
    float frac = 0.0f;
    uint32_t used = 0;
  };
  struct WarpKey {
    const void* spans = nullptr;
    size_t count = 0;
    friend bool operator==(const WarpKey&, const WarpKey&) = default;
  };
  static WarpKey keyOf(const TimeWarp& w) noexcept { return {w.spans().data(), w.spans().size()}; }
  // What a republished chain's stage adopts (trivially copyable).
  struct Run {
    std::array<NoteEvent, kDrumSeqMaxGate> held{};  // the gate notes, in press order
    uint32_t numHeld = 0;
    bool running = false;   // cycles are valid in the clock `song`
    bool song = false;
    int64_t expect = 0;     // the clock sample the next block continues at
    int64_t freeNow = 0;    // the free clock (samples since the gate's start)
    Cycle cur, next;
    std::array<Entry, kQueue> queue;
    uint32_t head = 0, count = 0;
    std::array<Off, kOffs> offs;
    uint32_t offHead = 0, offCount = 0;
    uint32_t nextId = 0;
    int32_t litStep = -2, litBar = -1;
    // DF.1: what the queued cycles were built from (the last build: every valid cycle is built from the same), so a
    // change is seen and the cycles built again from the playhead (drum_seq.h "Live changes").
    DrumSeqParams built;
    float builtVel = 0.0f;
    std::array<WarpKey, 3> builtWarp{};  // warp, warpBar, warpBeat (song clock)
    bool imageDirty = false;             // a new image arrived since the last build
    int64_t liveAt = INT64_MIN / 2;      // engine time of the last live rebuild (the rate limit)
    uint32_t liveSerial = 0;
    std::array<Fired, kQueue> fired;
    uint32_t firedCount = 0;
  };
  static_assert(std::is_trivially_copyable_v<Run>);

  Run r;
  const DrumSeqImage* image = nullptr;
  DrumSeqImage none;  // no figures, no kit
  uint32_t index = 0;
  uint64_t bars = 0, live = 0;
  std::vector<DrumTraceNote>* trace = nullptr;
  NoteStageStatus* status = nullptr;
  // DF.1: each mapping's raw value (slot + mods, as bits) at the last look: an unmoved slot costs a load and a
  // compare per block; `paramsDirty`: a move gave params other than the built ones (kept while rate-limited).
  std::vector<uint32_t> raw;
  bool rawValid = false, paramsDirty = false;
  // per block
  const NoteStageBlock* b = nullptr;
  EventBuffer* out = nullptr;
  DrumSeqParams p;  // read by build (readParams)
  const DrumSeqParams* base = nullptr;
  const std::vector<Mapping>* map = nullptr;
  // per build (scratch)
  DrumCycleShape shape;
  DrumFigure fig;
  DrumBar bar;
  std::array<double, kDrumMaxSteps + 1> stepAt{};  // each step's played clock sample; [n]: the cycle's end
  // GL.1: the same through the groove's bar layer alone ([0]) and its beat layer alone ([1]), for the drums whose Follow
  // is Bar / Beat (the straight 16ths: = stepAt; the free clock reads stepAt only).
  std::array<std::array<double, kDrumMaxSteps + 1>, 2> layerAt{};

  double sr() const noexcept { return b->clock.sampleRate > 0.0 ? b->clock.sampleRate : 48000.0; }
  int64_t ms(double v) const noexcept { return static_cast<int64_t>(std::llround(v * sr() / 1000.0)); }

  // ---- gate ----
  void stopGate() noexcept {
    r.numHeld = 0;
    r.running = false;
    r.cur.valid = r.next.valid = false;
    r.head = r.count = 0;
    r.firedCount = 0;
    if (status != nullptr && r.litStep != -1) {
      const int32_t lanes[1] = {-1};
      status->writePulse(0, -1, -1.0f);
      status->writeStep(lanes, 1, -1, 0);
    }
    r.litStep = -1;
    r.litBar = -1;
  }
  void handle(const NoteEvent& e) noexcept {
    switch (e.kind) {
      case NoteEventKind::NoteOn:
        if (r.numHeld >= kDrumSeqMaxGate) break;
        if (r.numHeld == 0) r.running = false;  // the gate starts: a new phrase at this frame
        r.held[r.numHeld++] = e;
        break;
      case NoteEventKind::NoteOff:
        for (uint32_t i = 0; i < r.numHeld; ++i)
          if (r.held[i].noteId == e.noteId) {
            for (uint32_t k = i + 1; k < r.numHeld; ++k) r.held[k - 1] = r.held[k];
            if (--r.numHeld == 0) stopGate();
            break;
          }
        break;
      case NoteEventKind::AllNotesOff:
      case NoteEventKind::AllSoundOff:
        stopGate();
        r.offHead = r.offCount = 0;  // (the voices release everything)
        out->push(e);
        break;
      default: break;  // a gate note's expression means nothing here
    }
  }

  // ---- note-offs ----
  void flushOffs(uint32_t f0, uint32_t f1) noexcept {
    const int64_t until = b->time + f1;
    while (r.offCount > 0) {
      const Off& o = r.offs[r.offHead];
      if (o.time >= until) break;
      if (o.id != 0) {
        const int64_t f = std::max<int64_t>(o.time - b->time, f0);
        out->push(noteOff(static_cast<uint32_t>(f), o.id));
      }
      r.offHead = (r.offHead + 1) % kOffs;
      --r.offCount;
    }
  }
  void noteOn(uint32_t frame, const Entry& e) noexcept {
    for (uint32_t i = 0; i < r.offCount; ++i) {  // the key is struck again: its last note ends here
      Off& o = r.offs[(r.offHead + i) % kOffs];
      if (o.id != 0 && o.key == e.key) {
        out->push(noteOff(frame, o.id));
        o.id = 0;
      }
    }
    if (r.offCount == kOffs) {
      const Off& o = r.offs[r.offHead];
      if (o.id != 0) out->push(noteOff(frame, o.id));
      r.offHead = (r.offHead + 1) % kOffs;
      --r.offCount;
    }
    const uint32_t id = stageNoteId(index, r.nextId++);
    // DS.4: the pad's key at the note's pitch (all pitch values 0: drumKeyHz exactly), a bend a glide from there
    float hz = drumKeyHz(e.key);
    if (e.cents != 0.0f) hz = static_cast<float>(static_cast<double>(hz) * std::exp2(static_cast<double>(e.cents) / 1200.0));
    NoteEvent on = engine::noteOn(frame, id, hz, e.velocity);
    on.key = e.key;
    if (!out->push(on)) return;
    if (e.bendCents != 0.0f) {
      const float to = static_cast<float>(static_cast<double>(hz) * std::exp2(static_cast<double>(e.bendCents) / 1200.0));
      (void)out->push(notePitch(frame, id, to, static_cast<uint32_t>(std::max<int64_t>(ms(e.bendMs), 1)), RampShape::Linear));
    }
    r.offs[(r.offHead + r.offCount++) % kOffs] = {b->time + frame + std::max<int64_t>(ms(kDrumSeqGateMs), 1), id, e.key};
    if (trace != nullptr) trace->push_back({id, r.numHeld > 0 ? r.held[r.numHeld - 1].noteId : 0u, e.key});  // offline only
    if (status != nullptr && e.step >= 0 && (e.step != r.litStep || e.bar != r.litBar)) {
      r.litStep = e.step;
      r.litBar = e.bar;
      const int32_t lanes[1] = {e.bar};
      status->writePulse(0, e.step, e.phase);
      status->writeStep(lanes, 1, e.step, 0);
    }
  }

  // ---- the song clock's ticks (as the arp's: note_stage.h "Clock") ----
  // The song sample (real) written tick `q` plays at: R(q) on its linear piece (`warped`; else q itself: the
  // straight 16ths), through the tempo map.
  double playedSample(Ticks q, bool warped, const TimeWarp& w) const noexcept {
    const TempoMap& tm = *b->clock.tempo;
    double frac = 0.0;
    if (warped && !w.identity()) {
      const double y = drumPlayedTick(w, q);
      const double wy = std::floor(y);
      q = static_cast<int64_t>(wy);
      frac = y - wy;
    }
    const double s0 = tm.ticksToSamplesF(q, sr());
    return frac == 0.0 ? s0 : s0 + frac * (tm.ticksToSamplesF(q + 1, sr()) - s0);
  }
  // The written tick playing at song sample `pos`.
  Ticks writtenTick(int64_t pos) const noexcept {
    const double ticks = b->clock.tempo->samplesToTicks(pos, sr());
    const TimeWarp& w = b->clock.warp;
    if (w.identity()) return static_cast<Ticks>(std::floor(ticks));
    WarpCursor cur;
    const WarpSegment g = w.segmentAtY(static_cast<Ticks>(std::floor(ticks)), cur);
    return static_cast<Ticks>(std::floor(static_cast<double>(g.x0) + (ticks - static_cast<double>(g.y0)) *
                                                                         (static_cast<double>(g.dx) / static_cast<double>(g.dy))));
  }
  // `shape` at written tick `tick` and its steps' played samples.
  void songShape(Ticks tick) noexcept {
    drumCycleAt(*image, b->clock.signatures, tick, shape);
    const bool warped = !shape.straight;
    const auto steps = [&](const TimeWarp& w, std::array<double, kDrumMaxSteps + 1>& at) {
      for (int32_t k = 0; k < shape.n; ++k)
        at[static_cast<size_t>(k)] = playedSample(shape.start + shape.src[static_cast<size_t>(k)], warped, w);
      at[static_cast<size_t>(shape.n)] = playedSample(shape.start + shape.length, warped, w);
    };
    steps(b->clock.warp, stepAt);
    // GL.1: each layer alone (always: a queued entry keeps the Follow it was built with; 2 × (n + 1) lookups a bar)
    steps(b->clock.warpBar, layerAt[0]);
    steps(b->clock.warpBeat, layerAt[1]);
  }
  // The step times an entry reads: its Follow's (the free clock: one set).
  const std::array<double, kDrumMaxSteps + 1>& stepsOf(WarpFollow f) const noexcept {
    if (!r.song || f == WarpFollow::Both) return stepAt;
    return layerAt[f == WarpFollow::Bar ? 0 : 1];
  }
  // The free clock's bar from clock sample `start`.
  void freeShape(double start, double length = 0.0) noexcept {
    const double bpm = b->clock.bpm > 0.0 && std::isfinite(b->clock.bpm) ? b->clock.bpm : 120.0;
    const double bpb = b->clock.beatsPerBar > 0.0 && std::isfinite(b->clock.beatsPerBar) ? b->clock.beatsPerBar : 4.0;
    int64_t beats = 4;
    if (std::floor(bpb) == bpb) beats = static_cast<int64_t>(bpb);
    else if (std::floor(2.0 * bpb) == 2.0 * bpb) beats = static_cast<int64_t>(2.0 * bpb);
    drumStraightCycle(0, static_cast<Ticks>(std::llround(bpb * static_cast<double>(kPpq))), drumFrameBeats(beats), shape);
    const double len = length > 0.0 ? length : std::max(bpb * 60.0 / bpm * sr(), 1.0);
    for (int32_t k = 0; k <= shape.n; ++k)
      stepAt[static_cast<size_t>(k)] = start + len * static_cast<double>(k) / static_cast<double>(shape.n);
  }

  // The clock sample of a queued event on the steps in `stepAt` (before the "not before `from`" clamp).
  int64_t sampleOf(const Entry& e) const noexcept {
    const auto s = static_cast<size_t>(e.timeStep);
    const std::array<double, kDrumMaxSteps + 1>& at = stepsOf(e.follow);
    double nominal = at[s];
    if (e.frac != 0.0f) nominal += static_cast<double>(e.frac) * (at[s + 1] - nominal);
    return roundSample(nominal + static_cast<double>(e.offsetMs) * (sr() / 1000.0));
  }
  // The cycle's clock samples from `stepAt`.
  void span(Cycle& c) const noexcept {
    const double t0 = stepAt[0], t1 = stepAt[static_cast<size_t>(shape.n)];
    c.s0 = roundSample(t0);
    c.s1 = std::max(roundSample(t1), c.s0 + 1);
    c.begin = t0;
    c.end = t1;
  }

  // ---- one bar: `shape` + `stepAt` → drumBar → the queue. Events whose step sounded before `from − grace` are left
  // out; the rest sound at `from` at the earliest — or, Early (a loop wrap onto a bar line: the bar built ahead played
  // them before the wrap), those that would sound before `from` are left out too. Live (DF.1, the bar built again
  // from the playhead `from`): exactly the events that sound at or after `from` and are not a note already handed
  // out (Fired). ----
  enum class Mode : uint8_t { Normal, Early, Live };
  // The params as the block has them (DS.2: read when a bar is built — every one of them acts on a bar — and, DF.1,
  // when a mapped slot moved: rawMoved; an unmoved block reads none, however many per-drum rows the device has).
  void readParams() noexcept {
    p = *base;
    const std::vector<Mapping>& mp = *map;
    const size_t n = mp.size();
    for (size_t i = 0; i < n;) {
      const Mapping& m = mp[i++];
      const bool have = m.param < b->params.size();
      float v = have ? m.offset + m.scale * b->params[m.param] : 0.0f;
      for (; i < n && mp[i].add; ++i)
        if (mp[i].param < b->mods.size()) v += b->mods[mp[i].param];
      if (have) setDrumSeqStageParam(p, m.id, v);
    }
  }
  // Whether a note of bar `phraseBar` like `x` was handed out already (each record matches once per rebuild).
  bool fired(const Entry& x, int32_t phraseBar) noexcept {
    for (uint32_t i = 0; i < r.firedCount; ++i) {
      Fired& f = r.fired[i];
      if (f.used != r.liveSerial && f.bar == phraseBar && f.key == x.key && f.step == x.step && f.timeStep == x.timeStep && f.frac == x.frac) {
        f.used = r.liveSerial;
        return true;
      }
    }
    return false;
  }
  void build(Cycle& c, int32_t phraseBar, const DrumCarry& carryIn, int64_t from, int64_t grace, Mode mode = Mode::Normal) noexcept {
    readParams();
    // DF.1: what every valid cycle is now built from
    r.built = p;
    r.builtVel = r.numHeld > 0 ? r.held[r.numHeld - 1].velocity : 0.0f;
    r.builtWarp = {keyOf(b->clock.warp), keyOf(b->clock.warpBar), keyOf(b->clock.warpBeat)};
    r.imageDirty = false;
    paramsDirty = false;
    const int32_t n = shape.n;
    const double t0 = stepAt[0], t1 = stepAt[static_cast<size_t>(n)];
    c.valid = true;
    c.start = shape.start;
    c.length = shape.length;
    c.n = n;
    span(c);
    c.phraseBar = phraseBar;
    c.carryIn = c.carryOut = carryIn;
    const DrumSeqKit& kit = image->kit;
    if (r.numHeld == 0) return;
    // no kit: silence (and no drumBar)
    if (!drumSeqBar(shape, stepAt.data(), (t1 - t0) / sr() * 1000.0, p, r.held[r.numHeld - 1].velocity, kit, phraseBar,
                    c.carryOut, fig, bar))
      return;
    ++bars;
    // what is left of the running bar moves to the front; the new events are inserted by time (stable)
    if (r.head > 0) {
      std::memmove(r.queue.data(), r.queue.data() + r.head, (r.count - r.head) * sizeof(Entry));
      r.count -= r.head;
      r.head = 0;
    }
    // DS.4: each drum's notes counted in bar order (the variation's draw), the fill's first note (its ramp's start)
    std::array<int32_t, kDrumRoleCount> nth{};
    double fillFrom = 2.0;
    for (int32_t i = 0; i < bar.count; ++i)
      if ((bar.events[static_cast<size_t>(i)].flags & kDrumEventFill) != 0) fillFrom = std::min(fillFrom, bar.events[static_cast<size_t>(i)].phase);
    for (int32_t i = 0; i < bar.count; ++i) {
      const DrumEvent& e = bar.events[static_cast<size_t>(i)];
      const auto role = static_cast<size_t>(e.role);
      const int32_t nthOfRole = role < nth.size() ? nth[role]++ : 0;
      const int16_t pad = kit.keyOf(e);
      if (pad < 0 || pad > 127) continue;  // the role has no pad
      const int32_t ps = std::clamp<int32_t>(e.step >= 0 ? e.step : e.parentStep, 0, n - 1);
      Entry x;
      x.timeStep = static_cast<int16_t>(ps);
      x.frac = e.step < 0 ? std::clamp(e.parentFrac, 0.0f, 1.0f) : 0.0f;
      x.offsetMs = 0.0f;
      x.follow = p.follow[static_cast<size_t>(e.role)];
      if (mode != Mode::Live && sampleOf(x) < from - grace) continue;  // its step / its place: before the gate / the playhead
      if (r.count >= kQueue) break;
      x.offsetMs = e.offsetMs + p.nudgeMs[static_cast<size_t>(e.role)];  // DS.2: the drum's Nudge
      const int64_t sounds = sampleOf(x);
      if (mode != Mode::Normal && sounds < from) continue;
      if (mode == Mode::Live) {
        x.key = pad;
        x.step = e.step;
        if (fired(x, phraseBar)) continue;  // (it sounded before the change, ahead of its step)
      }
      x.at = std::max(sounds, from);
      x.velocity = std::clamp(e.velocity * p.level[static_cast<size_t>(e.role)], 0.0f, 1.0f);  // DS.2: its Level
      const float fillAt = (e.flags & kDrumEventFill) != 0 && fillFrom < 1.0
                               ? static_cast<float>((e.phase - fillFrom) / (1.0 - fillFrom))
                               : -1.0f;
      x.cents = drumNoteCents(p, e.role, nthOfRole, fillAt, phraseBar, p.pattern.seed);  // DS.4
      x.bendCents = p.bendCents[role];
      x.bendMs = p.bendMs[role];
      x.phase = static_cast<float>(fig.phase[static_cast<size_t>(ps)]);
      x.key = pad;
      x.step = e.step;
      x.bar = phraseBar;
      uint32_t at = r.count++;
      for (; at > 0 && r.queue[at - 1].at > x.at; --at) r.queue[at] = r.queue[at - 1];
      r.queue[at] = x;
    }
  }

  // The gate starts (or the transport jumped) at clock sample `pos`: the phrase begins with the cycle there.
  void start(bool song, int64_t pos) noexcept {
    r.running = true;
    r.song = song;
    r.head = r.count = 0;
    r.firedCount = 0;
    r.next.valid = false;
    const int64_t grace = ms(kDrumGateGraceMs);
    if (song) {
      songShapeAt(pos, grace);  // (a gate just before a line waits for it)
    } else {
      r.freeNow = pos;
      freeShape(static_cast<double>(pos));
    }
    build(r.cur, 0, DrumCarry{}, pos, grace);
  }
  // `shape` at the bar under song sample `pos` (the bar line's own sample may read as the bar before it by a
  // rounding: then the next one).
  void songShapeAt(int64_t pos, int64_t grace) noexcept {
    songShape(writtenTick(pos));
    if (pos >= std::max(roundSample(stepAt[static_cast<size_t>(shape.n)]), roundSample(stepAt[0]) + 1) - grace)
      songShape(shape.start + shape.length);
  }
  // Whether `shape` (just made at c.start) is still the cycle `c` was built on.
  bool sameShape(const Cycle& c) const noexcept { return shape.start == c.start && shape.length == c.length && shape.n == c.n; }
  // The queued events of cycle `c` at their times on `stepAt` (not before `pos`).
  void place(Cycle& c, int64_t pos) noexcept {
    span(c);
    for (uint32_t i = r.head; i < r.count; ++i) {
      Entry& e = r.queue[i];
      if (e.bar == c.phraseBar) e.at = std::max(sampleOf(e), pos);
    }
  }
  // A tempo / signature edit while playing (StageClock::remapped): the song samples of the bars moved. What is
  // queued keeps its pattern and is re-timed on the new map — the queue holds exactly what has not sounded, so no
  // early note (a flam ahead of its step) is played twice and no late one is lost. A bar whose shape the edit changed
  // (a new signature: other steps) cannot keep its events: the running one is built again from the playhead on, the
  // one built ahead is dropped and built again when due.
  void retime(int64_t pos) noexcept {
    songShape(r.cur.start);
    if (!sameShape(r.cur)) {
      const int32_t bar0 = r.cur.phraseBar;
      const DrumCarry carry = r.cur.carryIn;
      r.head = r.count = 0;
      r.next.valid = false;
      songShapeAt(pos, 0);
      ++r.liveSerial;
      build(r.cur, bar0, carry, pos, 0, Mode::Live);  // (DF.1: what sounded ahead of its step is not played again)
      return;
    }
    place(r.cur, pos);
    if (r.next.valid) {
      songShape(r.next.start);
      if (sameShape(r.next)) {
        place(r.next, pos);
        r.next.s0 = r.cur.s1;  // (cycles tile)
        r.next.s1 = std::max(r.next.s1, r.next.s0 + 1);
      } else {
        uint32_t w = r.head;
        for (uint32_t i = r.head; i < r.count; ++i)
          if (r.queue[i].bar != r.next.phraseBar) r.queue[w++] = r.queue[i];
        r.count = w;
        r.next.valid = false;
      }
    }
    // by time again (stable; the map is monotone, so only offsets in ms reorder neighbours: near-sorted)
    for (uint32_t i = r.head + 1; i < r.count; ++i) {
      const Entry x = r.queue[i];
      uint32_t at = i;
      for (; at > r.head && r.queue[at - 1].at > x.at; --at) r.queue[at] = r.queue[at - 1];
      r.queue[at] = x;
    }
  }
  // A loop wrap to song sample `pos` while the gate is held: the phrase goes on. The bar there is the next bar of the
  // phrase and takes the last bar's carry (its fill lands, its anticipated crash is held through the 1).
  void wrapTo(int64_t pos) noexcept {
    const int64_t slack = ms(kDrumWrapSlackMs);
    int32_t bar0 = r.cur.phraseBar + 1;
    DrumCarry carry;         // (the bar was cut short: nothing to land)
    bool early = false;      // the notes of the bar at the loop end that sound ahead of it have sounded
    if (r.expect - r.cur.s0 <= slack) {  // the loop ended on the bar line this bar began at: it starts again here
      bar0 = r.cur.phraseBar;
      carry = r.cur.carryIn;
      early = true;
    } else if (r.cur.s1 - r.expect <= slack) {  // … on the line the running bar ends at
      carry = r.cur.carryOut;
      early = r.next.valid;
    }
    r.head = r.count = 0;
    r.next.valid = false;
    r.firedCount = 0;
    songShapeAt(pos, slack);
    early = early && pos - roundSample(stepAt[0]) <= slack;  // (only a bar that starts at the loop start has them)
    build(r.cur, bar0, carry, pos, slack, early ? Mode::Early : Mode::Normal);
  }
  void buildNext(int64_t pos, Mode mode = Mode::Normal) noexcept {
    if (r.song) songShape(r.cur.start + r.cur.length);
    else freeShape(r.cur.end);
    build(r.next, r.cur.phraseBar + 1, r.cur.carryOut, pos, 0, mode);
    r.next.s0 = r.cur.s1;  // (cycles tile)
    r.next.s1 = std::max(r.next.s1, r.next.s0 + 1);
  }

  // ---- DF.1: live changes (drum_seq.h "Live changes") ----
  // Whether a mapped slot moved since the last look (as bits: a NaN that stays NaN is no move).
  bool rawMoved() noexcept {
    const std::vector<Mapping>& mp = *map;
    const size_t n = mp.size();
    bool moved = !rawValid;
    for (size_t i = 0; i < n;) {
      const size_t k = i;
      const Mapping& m = mp[i++];
      float v = m.param < b->params.size() ? b->params[m.param] : 0.0f;
      for (; i < n && mp[i].add; ++i)
        if (mp[i].param < b->mods.size()) v += b->mods[mp[i].param];
      const uint32_t bits = std::bit_cast<uint32_t>(v);
      if (raw[k] != bits) {
        raw[k] = bits;
        moved = true;
      }
    }
    rawValid = true;
    return moved;
  }
  // Whether anything the queued cycles were built from differs now: the params as the bar reads them (a slot that
  // moves without changing them is no change), the gate's velocity, a new image, the region warps.
  bool liveChanged() noexcept {
    if (rawMoved()) {
      readParams();
      paramsDirty = !(p == r.built);
    }
    if (paramsDirty || r.imageDirty) return true;
    if (r.numHeld > 0 && r.held[r.numHeld - 1].velocity != r.builtVel) return true;
    return r.song && !(r.builtWarp[0] == keyOf(b->clock.warp) && r.builtWarp[1] == keyOf(b->clock.warpBar) &&
                       r.builtWarp[2] == keyOf(b->clock.warpBeat));
  }
  // The running cycle (and the one built ahead) built again at clock sample `pos` with the same bar of the phrase and
  // carry — the same seed, so what did not change plays as it would have — keeping only what sounds from `pos` on and
  // was not handed out. Whatever was queued and is gone is withdrawn (it had not sounded: the queue holds only those).
  void rebuildLive(int64_t pos) noexcept {
    const bool ahead = r.next.valid;
    r.head = r.count = 0;
    r.next.valid = false;
    if (r.song) {
      songShape(r.cur.start);
      if (shape.start != r.cur.start || shape.length != r.cur.length) songShapeAt(pos, 0);  // (new sections: another cycle)
    } else {
      freeShape(r.cur.begin, r.cur.end - r.cur.begin);
    }
    ++r.liveSerial;
    r.liveAt = b->time;
    ++live;
    build(r.cur, r.cur.phraseBar, r.cur.carryIn, pos, 0, Mode::Live);
    if (ahead) buildNext(pos, Mode::Live);
  }
  // Records `e` (just handed out) for live rebuilds.
  void noteFired(const Entry& e) noexcept {
    if (r.firedCount >= kQueue) return;  // (more than two bars' worth: not recorded)
    r.fired[r.firedCount++] = {e.bar, e.key, e.step, e.timeStep, e.frac, 0};
  }
  // The running cycle is now bar `phraseBar` of the phrase: the records of the bars before it go.
  void pruneFired(int32_t phraseBar) noexcept {
    uint32_t w = 0;
    for (uint32_t i = 0; i < r.firedCount; ++i)
      if (r.fired[i].bar >= phraseBar) r.fired[w++] = r.fired[i];
    r.firedCount = w;
  }

  // Clock samples [pos0, pos0 + (f1 − f0)) play at frames [f0, f1).
  void run(bool song, uint32_t f0, uint32_t f1, int64_t pos0, bool remapped, bool wrap) noexcept {
    if (!r.running || r.song != song) start(song, pos0);
    else if (remapped) retime(pos0);  // (song; the playhead's sample may have moved with the map, or not)
    else if (pos0 != r.expect) {
      if (wrap) wrapTo(pos0);
      else start(song, pos0);  // a locate
    }
    const int64_t end = pos0 + (f1 - f0);
    const int64_t ahead = ms(kDrumSeqLookaheadMs);
    // DF.1: a change builds the bar again from here — at most once per block, and under a moving control at most
    // every kDrumSeqLiveMs, unless a bar is to be built in this block anyway (it must not be built on stale values)
    if (liveChanged() && r.liveAt != b->time &&
        (b->time - r.liveAt >= ms(kDrumSeqLiveMs) || (!r.next.valid && end + ahead > r.cur.s1)))
      rebuildLive(pos0);
    int64_t pos = pos0;
    while (pos < end) {
      if (pos >= r.cur.s1) {
        if (!r.next.valid) buildNext(pos);
        r.cur = r.next;
        r.next.valid = false;
        pruneFired(r.cur.phraseBar);
        continue;
      }
      if (!r.next.valid && end + ahead > r.cur.s1) buildNext(pos);
      const int64_t lim = std::min(end, r.cur.s1);
      while (r.head < r.count && r.queue[r.head].at < lim) {
        const Entry& e = r.queue[r.head++];
        noteOn(f0 + static_cast<uint32_t>(std::max(e.at, pos) - pos0), e);
        noteFired(e);
      }
      pos = lim;
    }
    r.expect = end;
    if (!song) r.freeNow = end;
  }

  // Frames [f0, f1) of the block.
  void advance(uint32_t f0, uint32_t f1) noexcept {
    if (f0 >= f1) return;
    flushOffs(f0, f1);
    if (r.numHeld > 0) {
      const StageClock& c = b->clock;
      if (c.numSegments == 0 || c.segments == nullptr || c.tempo == nullptr) {
        run(false, f0, f1, r.running && !r.song ? r.freeNow : 0, false, false);
      } else {
        for (uint32_t i = 0; i < c.numSegments; ++i) {
          const ClockSegment& g = c.segments[i];
          const uint32_t a = std::max(f0, g.frame), z = std::min(f1, g.frame + g.len);
          if (a >= z) continue;
          if (g.song) run(true, a, z, g.pos + (a - g.frame), c.remapped && i == 0 && g.frame == 0 && a == 0, g.wrap && a == g.frame);
          else run(false, a, z, r.running && !r.song ? r.freeNow : 0, false, false);
        }
      }
    }
    flushOffs(f0, f1);
  }
};

DrumSeqStage::DrumSeqStage(const DrumSeqParams& params, std::vector<Mapping> map, std::shared_ptr<const DrumSeqImage> image,
                           std::shared_ptr<DrumSeqMailbox> box, std::shared_ptr<NoteStageStatus> status)
    : params_(params), first_(std::move(image)), box_(std::move(box)), status_(std::move(status)), s_(std::make_unique<State>()) {
  processFn = &DrumSeqStage::processStage;
  flushFn = &DrumSeqStage::flushStage;
  adoptFn = &DrumSeqStage::adoptStage;
  s_->image = first_ ? first_.get() : &s_->none;
  s_->status = status_.get();
  // each id's base mapping followed by its add mappings (cables, in the param's units)
  for (const Mapping& m : map) {
    if (m.add) continue;
    map_.push_back(m);
    for (const Mapping& a : map)
      if (a.add && a.id == m.id) map_.push_back(a);
  }
  s_->raw.assign(map_.size(), 0u);  // DF.1
}

DrumSeqStage::~DrumSeqStage() = default;

void DrumSeqStage::setIndex(uint32_t index) { s_->index = index; }
void DrumSeqStage::setTrace(std::vector<DrumTraceNote>* trace) noexcept { s_->trace = trace; }
uint32_t DrumSeqStage::heldCount() const noexcept { return s_->r.numHeld; }
uint64_t DrumSeqStage::barsBuilt() const noexcept { return s_->bars; }
uint64_t DrumSeqStage::liveRebuilds() const noexcept { return s_->live; }

bool DrumSeqStage::process(const NoteStageBlock& block, const EventList& in, EventBuffer& out) noexcept {  // RT-safe
  State& s = *s_;
  if (box_)
    if (const DrumSeqImage* t = box_->take()) {  // DF.1: the running bar is built again with it
      s.image = t;
      s.r.imageDirty = true;
    }
  if (in.count == 0 && s.r.numHeld == 0 && s.r.offCount == 0) return false;  // idle
  s.b = &block;
  s.out = &out;
  s.base = &params_;
  s.map = &map_;
  uint32_t at = 0;
  for (uint32_t i = 0; i < in.count; ++i) {
    const NoteEvent& e = in.events[i];
    const uint32_t f = std::min(e.frame, block.frames);
    s.advance(at, f);
    at = std::max(at, f);
    s.handle(e);
  }
  s.advance(at, block.frames);
  return s.r.numHeld > 0 || s.r.offCount > 0;
}

bool DrumSeqStage::processStage(void* self, const NoteStageBlock& block, const EventList& in, EventBuffer& out) noexcept {  // RT-safe
  return static_cast<DrumSeqStage*>(self)->process(block, in, out);
}

void DrumSeqStage::adoptStage(void* self, void* old) noexcept {  // RT-safe
  State& s = *static_cast<DrumSeqStage*>(self)->s_;
  const State& o = *static_cast<DrumSeqStage*>(old)->s_;
  s.r = o.r;
  // DF.1: another image (kit, sections) builds the running bar again; other params are seen at the next block (the
  // slots are read afresh — rawValid is false — and compared with Run::built)
  if (!(*s.image == *o.image)) s.r.imageDirty = true;
}

void DrumSeqStage::flushStage(void* self, uint32_t frame, EventBuffer& out, EventBuffer& held) noexcept {  // RT-safe
  State& s = *static_cast<DrumSeqStage*>(self)->s_;
  for (uint32_t i = 0; i < s.r.offCount; ++i) {
    const State::Off& o = s.r.offs[(s.r.offHead + i) % kOffs];
    if (o.id != 0) out.push(noteOff(frame, o.id));
  }
  s.r.offHead = s.r.offCount = 0;
  for (uint32_t i = 0; i < s.r.numHeld; ++i) {
    NoteEvent e = s.r.held[i];
    e.frame = frame;
    held.push(e);
  }
  s.b = nullptr;
  s.status = static_cast<DrumSeqStage*>(self)->status_.get();
  s.stopGate();
}

}  // namespace pq::engine
