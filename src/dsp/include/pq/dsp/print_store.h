#pragma once

// The print (VS.1; docs/plans/VS.md): what every source of the Visualizer sounded like, kept on the SONG's time instead of
// the stream's — a spectrogram "printed" on the timeline that playing a part again overwrites. It lives in pq_dsp because
// it stores dsp::SourceColumn (pq/dsp/source_analyzer.h) and nothing else; the views read it, the analysis worker writes it.
//
//   grid      a column is kPpq / 48 ticks (1/192 note, 10.4 ms at 120 BPM) × 384 rows. Being ticks, a print survives tempo
//             edits. Per cell: level (8 bits, 0.5 dB steps from −110 to +17 dB, 0 = nothing) and pan (8 bits, power
//             (R − L) / (R + L)); per 4 rows: width (8 bits, 0 … 2).
//   onto it   a cell is the POWER MEAN over the column's ticks of the analysed columns that overlap it, each weighted by the
//             overlap. Mean and not max, because shares between sources are sums of cells (energy()): a mean keeps
//             Σ power × time, whatever the tempo makes of the analysis' hop (several to a grid column: averaged; one across
//             several: in each), while a max would credit a source for its peaks once per column they touch.
//   zoom      levels 1 … 3 hold the power means of 4, 16 and 64 columns (their pan and width weighted by power): level k
//             has the same energy as the columns under it. A view draws the level with 0.5 … 2 columns per pixel.
//   chunks    64 columns (1 1/3 beats) with their three coarser levels. Cells exist only where there is sound: silence is a
//             revision number per column ("printed, and nothing there"), so an empty track costs 0.7 kB per chunk.
//   memory    at most Config::maxBytes (256 MB: about 40 source-minutes in full at 120 BPM). Beyond it a chunk gives up its
//             fine columns, then those of level 1 (of 74 KB 19 are left, then 5), and draws and sums with what it has: first what
//             nobody has seen lately, then what is on screen, never the chunk a source is writing. Only when none has any of these
//             left whole chunks go, so a long song with many tracks stays known from its first bar to its last. (A chunk's 0.7 kB
//             of revisions are never freed: 64 prints of an hour at 120 BPM are 256 MB of them.) shrink() asks for the same earlier,
//             of a project that is not shown.
//   revision  each column carries the revision of its track's edit it was printed at (≥ 1, rising; 0: never printed). It is
//             outdated where that is below the track's current one. A coarse column carries its oldest part's.
//             0 with a stamp: it was printed, and given up for the memory (View::gaveUp).
//
// Threads: ONE writer (the analysis worker: write / flush / clear), ONE reader (the UI: view()); neither ever waits.
//   - The reader works on a View; what it can reach stays allocated until the View is gone (EpochReclaimer: the writer
//     unpublishes, frees later). Making and dropping one is two atomic stores. Keep it for a frame's work, not longer.
//   - Cells are plain bytes the writer may be overwriting: a column read meanwhile can mix its old and new cells, each of
//     them valid. Every write ends with a new stamp for the column, stored after its cells (x86-64: stores stay in order,
//     as pq/core/tap_ring.h relies on), so: read the stamp, then the cells; a column that changed since shows a newer stamp
//     next time and is copied again.
//   - Never on the audio thread: the writer allocates.

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "pq/core/epoch_reclaimer.h"
#include "pq/core/time.h"
#include "pq/dsp/source_analyzer.h"

namespace pq::dsp {

// Which stretch of the song a stretch of the stream was: one entry per audio block (split where the song position jumps),
// joined while it runs on, kept for the newest kSegments pieces. Writer thread only; allocates nothing.
class PrintClock {
public:
  static constexpr uint32_t kSegments = 1024;
  // The `frames` frames from stream frame `at`: song position `tick` at the first, `ticksPerFrame` on. Stopped: nothing
  // of them is printed. Blocks come in stream order.
  void push(double at, double frames, double tick, double ticksPerFrame, bool playing) noexcept;
  double end() const noexcept { return count_ > 0 ? last().end : 0.0; }  // the stream frame it knows up to
  // The song spans of the stream frames [a, b), in stream order: f(tick0, tick1), tick0 < tick1. None for what was stopped
  // or is forgotten. A source's stream frames are the bus's minus its latency.
  template <class F>
  void spans(double a, double b, F&& f) const {
    uint32_t i = count_;
    while (i > 0 && at(i - 1).end > a) --i;
    for (; i < count_ && at(i).at < b; ++i) {
      const Segment& s = at(i);
      const double x = std::max(a, s.at), y = std::min(b, s.end);
      if (s.rate > 0.0 && y > x) f(s.tick + (x - s.at) * s.rate, s.tick + (y - s.at) * s.rate);
    }
  }

private:
  struct Segment {
    double at = 0.0, end = 0.0, tick = 0.0, rate = 0.0;  // rate 0: stopped
  };
  const Segment& at(uint32_t i) const noexcept { return ring_[(first_ + i) % kSegments]; }
  const Segment& last() const noexcept { return at(count_ - 1); }
  std::array<Segment, kSegments> ring_{};
  uint32_t first_ = 0, count_ = 0;
};

class PrintStore {
public:
  static constexpr uint32_t kRows = SourceColumn::kRows, kWidthCells = SourceColumn::kWidthCells;
  static constexpr Ticks kColumnTicks = kPpq / 48;
  static_assert(kColumnTicks * 48 == kPpq);
  static constexpr uint32_t kLevels = 4;  // columns of 1, 4, 16, 64 grid columns
  static constexpr uint32_t kChunkColumns = 64, kChunkNodes = 64 + 16 + 4 + 1;  // a chunk's columns, all levels
  static constexpr std::array<uint32_t, kLevels> kNodeAt{0, 64, 80, 84};        // where each level's start
  static constexpr uint32_t span(uint32_t level) noexcept { return 1u << (2 * level); }

  struct Config {
    // 40 prints that sound all the time stay known for 13 minutes at 120 BPM (in steps of 16 columns, 5 KB for every 64 of them,
    // what a song seen whole is drawn from); what is left holds the finer ones of what was seen or played last.
    size_t maxBytes = size_t{256} << 20;
    // Source numbers are below this; the publisher keeps a track's stable. (The engine's source slots, all of them: a
    // pointer each, a source is allocated by its first print. Over them the sums of the Visualizer's chains, VS.12.)
    uint32_t maxSources = 4096 + 3 * 64;
  };
  PrintStore() : PrintStore(Config{}) {}
  explicit PrintStore(const Config& config);
  ~PrintStore();  // no View may be left
  PrintStore(const PrintStore&) = delete;
  PrintStore& operator=(const PrintStore&) = delete;

  // ---- What a byte means -------------------------------------------------------------------------------------------------
  static constexpr float kDbStep = 0.5f, kDbFloor = -110.0f;  // level byte 1
  static float levelDb(uint8_t v) noexcept { return kDbFloor + kDbStep * (static_cast<float>(v) - 1.0f); }  // v ≥ 1
  const float* levelPowers() const noexcept { return power_.data(); }  // of all 256
  float levelPower(uint8_t v) const noexcept { return power_[v]; }                                          // 0: 0
  static float panOf(int8_t v) noexcept { return static_cast<float>(v) / 127.0f; }
  static float widthOf(uint8_t v) noexcept { return static_cast<float>(v) / 127.5f; }

  // ---- The writer ------------------------------------------------------------------------------------------------------------
  // `column` was the song's ticks [tick0, tick1) (PrintClock::spans of its frames). Spans that follow each other fill the
  // grid; anything else (a loop, a jump, a start) finishes the open grid column with what it has: a column heard for less
  // than half its length replaces an older print of it only if that is outdated. Before the song's start: nothing.
  // `keep` > 0 (VS.4b): it only fills in: a column that was printed at `keep` or later stays as it is.
  void write(uint32_t source, double tick0, double tick1, uint32_t revision, const SourceColumn& column, uint32_t keep = 0);
  // Playback stopped, or the source's stream ends: the open column and the coarse levels are brought up to date (else they
  // are as the columns complete them: a level's column every 4, 16, 64). Costs nothing when there is nothing open.
  void flush(uint32_t source);
  // VS.31: what is written is being played now, and is heard as far as it was written last (View::head). A print that is there as a whole
  // never says so.
  void follow(uint32_t source) noexcept;
  // OPT C3: the same where nothing is written, as what is printed there is what is played: heard up to the grid column of `tick`.
  void followTo(uint32_t source, double tick) noexcept;
  // VS.31: something (a clip) that sounded in the columns [c0, c1) of the song is not there any more. What was printed of it is as if it
  // never was; so is what is still to come of it, and what it smeared into the silence before it and rings on into after it. It is kept out
  // of every reader's sight until show() or until room is needed: it goes before anything else does.
  struct Gone {
    uint32_t id = 0;         // its number: the same one for all sources
    uint32_t uncovered = 0;  // the number of what lay over it until now: itself, or what came to its place after it
    int64_t place0 = 0, place1 = 0;                // where it lay
    int64_t early = 0, c0 = 0, c1 = 0, until = 0;  // the part of it that nothing lies over; the smear reaches back to `early`, the tail to `until` at most
    bool tail = false;       // only what of its tail goes on at c0 = c1, where something else lay that is gone
    bool joined = false;     // something else was right before it, and may ring on there: what sounds before it says nothing about its tail
    bool first = true;       // it left just now (else long ago, and only what lay over it does)
    uint32_t below = 0;      // what is printed without it has this revision or a higher one
  };
  // A column that one of the sources `others` sounds in stays: they have nothing of it, so what is there is not all its.
  // False: nothing of it was ever printed here (a step of a drag), and it is forgotten.
  bool hide(uint32_t source, const Gone& g, std::span<const uint32_t> others = {});
  // `id` is there from `revision` on, for the first time or again: what was hidden of it, or because it went away from over it, is back where
  // nothing was printed since. One that is hidden without ever having been shown was there from the start.
  void show(uint32_t source, uint32_t id, uint32_t revision);
  // Forgets a source (its track is gone, its number is free again).
  void clear(uint32_t source);
  // Now, and only once: down to `bytes`, as far as that goes without forgetting anything. The longest unseen chunks give up their fine
  // columns, then those of level 1; what was on screen last stays as it is, and so do the coarse columns of all (5 KB a chunk) and what is
  // hidden. What is written afterwards has all of Config::maxBytes again.
  void shrink(size_t bytes);

  // ---- Either thread ----------------------------------------------------------------------------------------------------------
  uint32_t stamp() const noexcept { return stamp_.load(std::memory_order_acquire); }  // rises with every change
  size_t bytes() const noexcept { return bytes_.load(std::memory_order_relaxed); }
  bool any(uint32_t source) const noexcept { return this->source(source) != nullptr; }  // printed anywhere, ever (or since clear())

  // ---- The reader ------------------------------------------------------------------------------------------------------------
  // One level's columns of one chunk. `cells` is false where the columns are silent or not printed: revision tells which.
  struct Block {
    int64_t column = 0;     // the grid column its first column starts at
    uint32_t level = 0;     // coarser than asked for where the finer ones were given up
    uint32_t columns = 0;   // how many, span(level) grid columns each
    bool cells = false;
    const uint8_t* levels = nullptr;  // column i, row r: levels[i · kRows + r]
    const int8_t* pans = nullptr;     // the same shape
    const uint8_t* widths = nullptr;  // widths[i · kWidthCells + cell]
    uint32_t stamp = 0;     // the newest change in it: keep it, and next time copy the columns whose stamp is above it
    const std::atomic<uint32_t>* stamps = nullptr;     // per column
    const std::atomic<uint32_t>* revisions = nullptr;  // per column
  };
  // Part of the picture: a stretch of time, frequency and pan. A box is one, a drawn loop a list of thin ones (cut them
  // at multiples of 4 columns where the view is wide: such a slice is read from one coarse column, not from 4 or 5 fine).
  struct Region {
    Ticks from = 0, to = 0;
    float fLo = SourceColumn::kFMin, fHi = SourceColumn::kFMax;
    float panLo = -1.0f, panHi = 1.0f;  // cells whose own pan lies in it (over whole ranges in steps of 4 columns)
  };

  class View {
  public:
    ~View() { store_->gate_.goOffline(store_->reader_); }
    View(const View&) = delete;
    View& operator=(const View&) = delete;

    // The blocks of `source` that overlap the grid columns [c0, c1), at `level`: f(const Block&), in order; chunks nothing
    // was ever printed in are left out. They count as seen.
    template <class F>
    void blocks(uint32_t source, int64_t c0, int64_t c1, uint32_t level, F&& f) const {
      const Source* s = store_->source(source);
      if (s == nullptr) return;
      const int64_t end = std::min<int64_t>((c1 + kChunkColumns - 1) >> kChunkShift, int64_t{kPages} * kPageChunks);
      for (int64_t i = std::max<int64_t>(c0 >> kChunkShift, 0); i < end; ++i) {
        Chunk* c = s->chunk(i);
        if (c != nullptr) f(store_->block(*c, i, level));
      }
    }
    // The revision a grid column was printed at (0: never).
    uint32_t revision(uint32_t source, int64_t column) const noexcept;
    // VS.31: the grid column the writer is in or was in last (follow()): of the pass of the song that is playing it has printed what lies
    // before it; from it on there is what an earlier pass left. −1: nobody has said so.
    int64_t head(uint32_t source) const noexcept {
      const Source* s = store_->source(source);
      return s != nullptr ? s->head.load(std::memory_order_acquire) : -1;
    }
    // Whether it was printed and is not known any more: the memory was full (Config::maxBytes). Printed again, never, or hidden: false.
    bool gaveUp(uint32_t source, int64_t column) const noexcept;
    // Whether every column of [from, to) was printed at `revision` or later.
    bool printed(uint32_t source, Ticks from, Ticks to, uint32_t revision) const noexcept;
    // Σ power × ticks of a source's cells in the regions (which must not overlap): what shares are made of. Whole stretches
    // are read from the coarse levels: 16 sources over 8 bars take 0.05 ms, 0.8 with a pan range or as
    // a drawn loop (bench/RESULTS.md, on a busy machine). `weight`: a factor for each of the kRows rows (null: 1). `lean`, −1 … 1: as if
    // both sides had been turned up or down by what (1 + lean · pan) makes of a cell's power; the regions' pans are those after it.
    double energy(uint32_t source, std::span<const Region> regions, const float* weight = nullptr, float lean = 0.0f) const noexcept;

  private:
    friend class PrintStore;
    explicit View(PrintStore& s) noexcept : store_(&s) { s.gate_.goOnline(s.reader_); }
    PrintStore* store_;
  };
  // Reader thread, one at a time. `look`: false for a reader that only follows what is being printed between two looks at
  // everything it shows (VS.2): what the last look showed still counts as on screen.
  View view(bool look = true) noexcept {
    if (look) looks_.fetch_add(1, std::memory_order_relaxed);
    return View(*this);
  }

private:
  static constexpr uint32_t kChunkShift = 6, kPageChunks = 256, kPages = 256;  // 65536 chunks: 87,381 beats
  template <uint32_t N>
  struct Cells {
    alignas(64) std::array<uint8_t, size_t{N} * kRows> level;
    alignas(64) std::array<int8_t, size_t{N} * kRows> pan;
    alignas(64) std::array<uint8_t, size_t{N} * kWidthCells> width;
  };
  // A chunk's cells in three parts, given up one after the other (makeRoom): 55, 14 and 4 KB.
  using Fine = Cells<kChunkColumns>;
  using Mid = Cells<kNodeAt[2] - kNodeAt[1]>;        // level 1
  using Coarse = Cells<kChunkNodes - kNodeAt[2]>;    // levels 2 and 3
  struct Chunk {
    std::atomic<Fine*> fine{nullptr};      // all null: silent or not printed
    std::atomic<Mid*> mid{nullptr};        // never null while fine is not
    std::atomic<Coarse*> coarse{nullptr};  // never null while mid is not
    std::atomic<uint64_t> sound{0};        // bit c: column c has cells over 0
    std::atomic<uint32_t> behind{0};       // bit n: coarse column n does not have its newest parts yet
    std::atomic<uint64_t> hidden{0};       // bit c: column c is not printed because it was hidden
    std::atomic<uint32_t> stamp{0};
    std::atomic<uint32_t> fineSeen{0}, midSeen{0}, coarseSeen{0};  // the look (View) that last showed them
    std::array<std::atomic<uint32_t>, kChunkNodes> stamps{}, revisions{};
  };
  struct Page {
    std::array<std::atomic<Chunk*>, kPageChunks> chunks{};
  };
  // One column of one level. No cells: null.
  struct Node {
    const uint8_t* level = nullptr;
    const int8_t* pan = nullptr;
    const uint8_t* width = nullptr;
  };
  struct Parts {
    const Fine* fine = nullptr;
    const Mid* mid = nullptr;
    const Coarse* coarse = nullptr;
    // Read in this order: the writer makes them in the other one, and gives them up in this one.
    explicit Parts(const Chunk& c) noexcept
        : fine(c.fine.load(std::memory_order_seq_cst)), mid(c.mid.load(std::memory_order_seq_cst)), coarse(c.coarse.load(std::memory_order_seq_cst)) {}
    uint32_t finest() const noexcept { return fine != nullptr ? 0 : mid != nullptr ? 1 : 2; }
    Node at(uint32_t level, uint32_t i) const noexcept {
      const auto of = [](const auto* p, size_t n) noexcept { return p == nullptr ? Node{} : Node{&p->level[n * kRows], &p->pan[n * kRows], &p->width[n * kWidthCells]}; };
      return level == 0 ? of(fine, i) : level == 1 ? of(mid, i) : of(coarse, size_t{kNodeAt[level]} - kNodeAt[2] + i);
    }
  };
  // The grid column being filled (writer only).
  struct Pen {
    int64_t column = -1;     // −1: none
    int64_t chunk = -1;      // the chunk last written, whose coarse columns may be behind; −1: none
    double end = 0.0;        // the song tick the last span reached
    double covered = 0.0;    // ticks of the column heard
    uint32_t revision = 0;
    uint32_t keep = 0;       // the highest `keep` of what is in it
    bool sound = false;      // the sums hold something
    alignas(32) std::array<float, kRows> power{}, side{};
    alignas(32) std::array<float, kWidthCells> width{}, weight{};
  };
  // Writer only, of what can be hidden. When it was there: printed at the revisions [from, below).
  static constexpr uint32_t kStill = ~0u;  // (`below`: it is there now)
  struct Stay {
    uint32_t id = 0, from = 0, below = kStill;
  };
  // What is still being printed of it: hidden, too.
  struct Hide {
    uint32_t tag = 0, from = 0, below = 0;
    int64_t c0 = 0, c1 = 0;
  };
  struct Source {
    std::array<std::atomic<Page*>, kPages> pages{};
    Pen pen;
    // Writer only. What was hidden, column by column; there a column's stamp is its tag, and only the finest level counts.
    Source* shelf = nullptr;
    std::vector<std::pair<uint32_t, uint32_t>> tags;  // (whose it is, what lay over it: Gone), by tag
    std::vector<Stay> stays;                          // the oldest first
    std::vector<Hide> hides;
    std::atomic<int64_t> head{-1};
    Chunk* chunk(int64_t i) const noexcept {
      const Page* p = pages[static_cast<size_t>(i) / kPageChunks].load(std::memory_order_seq_cst);
      return p != nullptr ? p->chunks[static_cast<size_t>(i) % kPageChunks].load(std::memory_order_seq_cst) : nullptr;
    }
  };

  Source* source(uint32_t i) const noexcept {
    return i < sources_.size() ? sources_[i].load(std::memory_order_seq_cst) : nullptr;
  }
  Block block(Chunk& c, int64_t index, uint32_t level) const noexcept;
  Chunk* chunkFor(Source& s, int64_t index);
  bool cellsFor(Chunk& c);
  void commit(Source& s);                       // the pen's column into its chunk
  void store(Chunk& c, uint32_t column, Pen& p);
  // The cells of one column, or silence (null).
  void place(Chunk& c, uint32_t column, const uint8_t* level, const int8_t* pan, const uint8_t* width, uint32_t revision);
  void move(Chunk& from, Chunk& to, uint32_t column);  // from the picture to the shelf or back; `from` is as never printed then
  void release(Source* s);                             // and all it has
  void settle(Chunk& c, uint32_t mask) noexcept;  // builds the coarse columns of `mask` that are behind
  void build(Chunk& c, uint32_t node) noexcept;   // one coarse column from its four parts
  void touch(Chunk& c, uint32_t node, uint32_t revision) noexcept;
  void makeRoom(size_t bytes, const Chunk* keep);
  // Down to `most` with `bytes` more. `gently`: only what shrink() may take.
  void giveUp(size_t bytes, size_t most, const Chunk* keep, bool gently);
  template <class T>
  void drop(Chunk& c, std::atomic<T*>& part);  // the levels over it take over
  void freeCells(Chunk& c);   // it is silent now: the revisions stay
  void forget(Chunk& c);      // as if never printed, but for what View::gaveUp says
  template <class T>
  void retire(T* p, size_t bytes);
  void encode(const float* power, const float* side, const float* width, uint8_t* level, int8_t* pan, uint8_t* w) const noexcept;
  struct Query {
    float r0 = 0.0f, r1 = 0.0f;    // rows
    int32_t panLo = -127, panHi = 127;
    bool panned = false;           // only the cells of those pans
    float lean = 0.0f;             // View::energy
    const float* weight = nullptr; // never null in a sum
  };
  double rows(const uint8_t* level, const int8_t* pan, const Query& q) const noexcept;
  // Σ power × columns of [a, b) (grid columns within the chunk) in column i of `level` and what is under it.
  double sum(const Chunk& c, const Parts& parts, uint32_t level, uint32_t i, double a, double b, const Query& q) const noexcept;

  Config cfg_;
  std::vector<std::atomic<Source*>> sources_;
  std::atomic<uint32_t> stamp_{0}, looks_{1};
  std::atomic<size_t> bytes_{0};
  EpochReclaimer gate_{1};
  EpochReclaimer::ReaderId reader_{0};
  alignas(32) std::array<float, 256> power_{};                   // a level byte's power
  alignas(32) std::array<float, 8> lo_{}, mid_{}, hi_{};         // the same as a product: bits 0–2, 3–5, 6–7
};

}  // namespace pq::dsp
