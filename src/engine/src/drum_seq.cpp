// DR.3: the Drum Sequencer note stage (pq/engine/drum_seq.h).
#include "pq/engine/drum_seq.h"

#include <algorithm>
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
  if (id == DrumSeqParamId::Groups) {
    const auto n = static_cast<int32_t>(std::size(kDrumGroupPresets));
    p.groups = std::isfinite(value) ? std::clamp(static_cast<int32_t>(std::lround(value)), 0, n - 1) : 0;
    return;
  }
  setDrumSeqParam(p.pattern, id, value);
}

int32_t drumFrameBeats(int64_t numerator) noexcept {  // RT-safe
  int64_t b = std::max<int64_t>(numerator, 1);
  while (b > kDrumMaxBeats && b % 2 == 0) b /= 2;
  return static_cast<int32_t>(std::min<int64_t>(b, kDrumMaxBeats));
}

DrumGroups drumGroupsOf(int32_t index, int32_t beats) noexcept {  // RT-safe
  const auto n = static_cast<int32_t>(std::size(kDrumGroupPresets));
  if (index <= 0 || index >= n) return autoDrumGroups(beats);
  return parseDrumGroups(kDrumGroupPresets[static_cast<size_t>(index)], beats);
}

float drumKeyHz(int32_t key) noexcept {  // RT-safe
  return static_cast<float>(440.0 * std::exp2((static_cast<double>(key) - 69.0) / 12.0));
}

double drumPlayedTick(const TimeWarp& w, Ticks q) noexcept {  // RT-safe
  if (w.identity()) return static_cast<double>(q);
  WarpCursor cur;
  const WarpSegment g = w.segmentAtY(w.fwd(q, cur), cur);
  return static_cast<double>(g.y0) + static_cast<double>(q - g.x0) * static_cast<double>(g.dy) / static_cast<double>(g.dx);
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
  DrumFrame frame;
  frame.beats = shape.beats;
  frame.groups = drumGroupsOf(params.groups, shape.beats);
  frame.barMs = barMs;
  DrumParams dp = params.pattern;
  if (std::isfinite(gateVelocity))
    dp.density = std::clamp(dp.density * (std::max(gateVelocity, 0.0f) / kDrumGateFullVelocity), 0.0f, 2.0f);
  drumBar(fig, frame, dp, kit.shape(), barInPhrase, carry, out);
  return true;
}

void drumStraightCycle(Ticks start, Ticks length, int32_t beats, DrumCycleShape& out) noexcept {  // RT-safe
  out.start = start;
  out.length = std::max<Ticks>(length, 1);
  out.beats = beats;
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
  if (signatures != nullptr) {
    const int64_t bar = signatures->ticksToBarBeat(tick).bar;
    const TimeSignature sig = signatures->signatureAtBar(bar);
    bar0 = signatures->barToTicks(bar);
    barLen = std::max<Ticks>(ticksPerBar(sig), 1);
    numerator = sig.numerator;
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
        out.start = bar0;
        out.length = barLen;
        out.beats = drumFrameBeats(numerator);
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
      const int64_t k = sec->period / barLen;
      if (numerator * k <= kDrumMaxBeats) {
        out.start = bar0 - into;
        out.length = sec->period;
        out.beats = static_cast<int32_t>(numerator * k);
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
}

// ---- The stage ----------------------------------------------------------------------------------------------------------
struct DrumSeqStage::State {
  struct Entry {
    int64_t at = 0;        // the clock sample it sounds at (song sample / free sample)
    float velocity = 0.0f;
    float phase = 0.0f;    // its step's place in the cycle (the status)
    int16_t key = -1;
    int16_t step = -1;     // −1: an ornament
    int32_t bar = 0;       // its bar in the phrase
  };
  struct Cycle {
    bool valid = false;
    Ticks start = 0, length = 0;  // song clock: written ticks
    int64_t s0 = 0, s1 = 0;       // clock samples [s0, s1)
    double end = 0.0;             // its real-valued end (the free clock's next start)
    int32_t phraseBar = 0;
    DrumCarry carryIn, carryOut;
  };
  struct Off {
    int64_t time = 0;  // engine sample time
    uint32_t id = 0;   // 0: already sent
    int16_t key = -1;
  };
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
  };
  static_assert(std::is_trivially_copyable_v<Run>);

  Run r;
  const DrumSeqImage* image = nullptr;
  DrumSeqImage none;  // no figures, no kit
  uint32_t index = 0;
  uint64_t bars = 0;
  std::vector<DrumTraceNote>* trace = nullptr;
  NoteStageStatus* status = nullptr;
  // per block
  const NoteStageBlock* b = nullptr;
  EventBuffer* out = nullptr;
  DrumSeqParams p;
  // per build (scratch)
  DrumCycleShape shape;
  DrumFigure fig;
  DrumBar bar;
  std::array<double, kDrumMaxSteps + 1> stepAt{};  // each step's played clock sample; [n]: the cycle's end

  double sr() const noexcept { return b->clock.sampleRate > 0.0 ? b->clock.sampleRate : 48000.0; }
  int64_t ms(double v) const noexcept { return static_cast<int64_t>(std::llround(v * sr() / 1000.0)); }

  // ---- gate ----
  void stopGate() noexcept {
    r.numHeld = 0;
    r.running = false;
    r.cur.valid = r.next.valid = false;
    r.head = r.count = 0;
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
    NoteEvent on = engine::noteOn(frame, id, drumKeyHz(e.key), e.velocity);
    on.key = e.key;
    if (!out->push(on)) return;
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
  // The song sample (real) written tick `q` plays at: R(q) on its linear piece, through the tempo map.
  double playedSample(Ticks q) const noexcept {
    const TempoMap& tm = *b->clock.tempo;
    double frac = 0.0;
    if (!b->clock.warp.identity()) {
      const double y = drumPlayedTick(b->clock.warp, q);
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
    for (int32_t k = 0; k < shape.n; ++k) stepAt[static_cast<size_t>(k)] = playedSample(shape.start + shape.src[static_cast<size_t>(k)]);
    stepAt[static_cast<size_t>(shape.n)] = playedSample(shape.start + shape.length);
  }
  // The free clock's bar from clock sample `start`.
  void freeShape(double start) noexcept {
    const double bpm = b->clock.bpm > 0.0 && std::isfinite(b->clock.bpm) ? b->clock.bpm : 120.0;
    const double bpb = b->clock.beatsPerBar > 0.0 && std::isfinite(b->clock.beatsPerBar) ? b->clock.beatsPerBar : 4.0;
    int64_t beats = 4;
    if (std::floor(bpb) == bpb) beats = static_cast<int64_t>(bpb);
    else if (std::floor(2.0 * bpb) == 2.0 * bpb) beats = static_cast<int64_t>(2.0 * bpb);
    drumStraightCycle(0, static_cast<Ticks>(std::llround(bpb * static_cast<double>(kPpq))), drumFrameBeats(beats), shape);
    const double len = std::max(bpb * 60.0 / bpm * sr(), 1.0);
    for (int32_t k = 0; k <= shape.n; ++k)
      stepAt[static_cast<size_t>(k)] = start + len * static_cast<double>(k) / static_cast<double>(shape.n);
  }

  // ---- one bar: `shape` + `stepAt` → drumBar → the queue. Events whose step sounded before `from − grace` are left
  // out; the rest sound at `from` at the earliest. ----
  void build(Cycle& c, int32_t phraseBar, const DrumCarry& carryIn, int64_t from, int64_t grace) noexcept {
    const int32_t n = shape.n;
    const double t0 = stepAt[0], t1 = stepAt[static_cast<size_t>(n)];
    c.valid = true;
    c.start = shape.start;
    c.length = shape.length;
    c.s0 = roundSample(t0);
    c.s1 = std::max(roundSample(t1), c.s0 + 1);
    c.end = t1;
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
    const double perMs = sr() / 1000.0;
    for (int32_t i = 0; i < bar.count; ++i) {
      const DrumEvent& e = bar.events[static_cast<size_t>(i)];
      const int16_t pad = kit.keyOf(e);
      if (pad < 0 || pad > 127) continue;  // the role has no pad
      const int32_t ps = std::clamp<int32_t>(e.step >= 0 ? e.step : e.parentStep, 0, n - 1);
      double nominal = stepAt[static_cast<size_t>(ps)];
      if (e.step < 0)
        nominal += static_cast<double>(std::clamp(e.parentFrac, 0.0f, 1.0f)) * (stepAt[static_cast<size_t>(ps) + 1] - nominal);
      if (roundSample(nominal) < from - grace) continue;  // before the gate / the playhead
      if (r.count >= kQueue) break;
      Entry x;
      x.at = std::max(roundSample(nominal + static_cast<double>(e.offsetMs) * perMs), from);
      x.velocity = std::clamp(e.velocity, 0.0f, 1.0f);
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
    r.next.valid = false;
    const int64_t grace = ms(kDrumGateGraceMs);
    if (song) {
      songShape(writtenTick(pos));
      // (the bar line's own sample may read as the bar before it by a rounding; a gate just before a line waits for it)
      if (pos >= std::max(roundSample(stepAt[static_cast<size_t>(shape.n)]), roundSample(stepAt[0]) + 1) - grace)
        songShape(shape.start + shape.length);
    } else {
      r.freeNow = pos;
      freeShape(static_cast<double>(pos));
    }
    build(r.cur, 0, DrumCarry{}, pos, grace);
  }
  // A tempo edit under the playhead: the running bar again, at its new times.
  void retime(int64_t pos) noexcept {
    const int32_t bar0 = r.cur.phraseBar;
    const DrumCarry carry = r.cur.carryIn;
    r.head = r.count = 0;
    r.next.valid = false;
    songShape(writtenTick(pos));
    if (pos >= std::max(roundSample(stepAt[static_cast<size_t>(shape.n)]), roundSample(stepAt[0]) + 1)) songShape(shape.start + shape.length);
    build(r.cur, bar0, carry, pos, 0);
  }
  void buildNext(int64_t pos) noexcept {
    if (r.song) songShape(r.cur.start + r.cur.length);
    else freeShape(r.cur.end);
    build(r.next, r.cur.phraseBar + 1, r.cur.carryOut, pos, 0);
    r.next.s0 = r.cur.s1;  // (cycles tile)
    r.next.s1 = std::max(r.next.s1, r.next.s0 + 1);
  }

  // Clock samples [pos0, pos0 + (f1 − f0)) play at frames [f0, f1).
  void run(bool song, uint32_t f0, uint32_t f1, int64_t pos0, bool remapped) noexcept {
    if (!r.running || r.song != song || (pos0 != r.expect && !remapped)) start(song, pos0);
    else if (remapped && pos0 != r.expect) retime(pos0);
    const int64_t end = pos0 + (f1 - f0);
    const int64_t ahead = ms(kDrumSeqLookaheadMs);
    int64_t pos = pos0;
    while (pos < end) {
      if (pos >= r.cur.s1) {
        if (!r.next.valid) buildNext(pos);
        r.cur = r.next;
        r.next.valid = false;
        continue;
      }
      if (!r.next.valid && end + ahead > r.cur.s1) buildNext(pos);
      const int64_t lim = std::min(end, r.cur.s1);
      while (r.head < r.count && r.queue[r.head].at < lim) {
        const Entry& e = r.queue[r.head++];
        noteOn(f0 + static_cast<uint32_t>(std::max(e.at, pos) - pos0), e);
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
        run(false, f0, f1, r.running && !r.song ? r.freeNow : 0, false);
      } else {
        for (uint32_t i = 0; i < c.numSegments; ++i) {
          const ClockSegment& g = c.segments[i];
          const uint32_t a = std::max(f0, g.frame), z = std::min(f1, g.frame + g.len);
          if (a >= z) continue;
          if (g.song) run(true, a, z, g.pos + (a - g.frame), c.remapped && i == 0 && g.frame == 0 && a == 0);
          else run(false, a, z, r.running && !r.song ? r.freeNow : 0, false);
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
}

DrumSeqStage::~DrumSeqStage() = default;

void DrumSeqStage::setIndex(uint32_t index) { s_->index = index; }
void DrumSeqStage::setTrace(std::vector<DrumTraceNote>* trace) noexcept { s_->trace = trace; }
uint32_t DrumSeqStage::heldCount() const noexcept { return s_->r.numHeld; }
uint64_t DrumSeqStage::barsBuilt() const noexcept { return s_->bars; }

bool DrumSeqStage::process(const NoteStageBlock& block, const EventList& in, EventBuffer& out) noexcept {  // RT-safe
  State& s = *s_;
  if (box_)
    if (const DrumSeqImage* t = box_->take()) s.image = t;  // (used from the next bar built)
  if (in.count == 0 && s.r.numHeld == 0 && s.r.offCount == 0) return false;  // idle
  s.b = &block;
  s.out = &out;
  s.p = params_;
  const size_t n = map_.size();
  for (size_t i = 0; i < n;) {
    const Mapping& m = map_[i++];
    const bool have = m.param < block.params.size();
    float v = have ? m.offset + m.scale * block.params[m.param] : 0.0f;
    for (; i < n && map_[i].add; ++i)
      if (map_[i].param < block.mods.size()) v += block.mods[map_[i].param];
    if (have) setDrumSeqStageParam(s.p, m.id, v);
  }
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
  static_cast<DrumSeqStage*>(self)->s_->r = static_cast<DrumSeqStage*>(old)->s_->r;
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
