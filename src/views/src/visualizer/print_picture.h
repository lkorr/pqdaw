#pragma once

// VS.2: the Visualizer's spectrogram as a picture: the prints of all shown sources (pq/dsp/print_store.h) composed into one
// texture that the song's time scrolls and zooms over.
//
//   texture    a ring of song columns at the level being drawn (PrintStore's 1, 4, 16, 64 grid columns each: the one that
//              puts 0.5 … 2 columns on a pixel, none coarser than needed), column n at place n mod the ring's size. So
//              neighbours in the song are neighbours in the texture: nothing can show a seam, scrolling and zooming only
//              move one quad (two where the ring wraps; a spare line at each end holds the neighbour across it). It lies
//              on its side, a column a texture LINE: what the store holds together stays together, and a new column is one
//              small copy.
//   composing  a column is composed (print_compose.h) when it comes into view, when one of the shown sources printed it
//              anew (its stamps), or when what is shown changed (setSources: the set, a colour, a hover, an edit that
//              outdates it). Only those columns, only then. What merely changed its looks is spread over frames
//              (kFrameCells a look; around a hand that drags something on a fast display first, hurry()); what is missing never waits,
//              but in a page that is turned (comeFrom()).
//   the paint EQ (VS.4)   a print holds what was heard, the EQ of that moment included. Source::then says which gain that
//              was, by the revision a column was printed at, Source::now what it is now; the column is drawn as printed ×
//              now / then (power, row by row, at the column's ticks). So an edit of the EQ is seen at once, without playing,
//              and a column that is printed again carries the new revision and needs less of it, or nothing: the picture
//              does not change by it. What `now` does otherwise than before decides which columns are composed again.
//   all together (VS.4b)   what is done to all shown sources after they were tapped, so that no print has it in it (the master's
//              EQ, over a group's members the group's): setAll(). It is applied once per column, not once per source, and while
//              there is one the ring keeps every column's mix (mixColumn: 6 bytes a cell, about 9 MB for a wide window), so a
//              drag of it only lights columns again: as cheap with 16 sources as with one.
//   a chain (VS.12)   setChain(): the group's or the master's that all shown sources go into.
//              gain   After: each source (but what the chain added, a source of its own) is drawn times what the chain did to everything
//                     at that time and frequency, once per column for all of them. It is measured, not calculated: an estimate.
//              sum    Summed: a cell is as bright as the sum's own print, in a blend of the sources' colours (sum_compose.h). What
//                     dims a source while another name is hovered dims its colour there, not the sum.
//              Its own EQs are in both prints: they have its now and then. A column that was never printed after the chain is drawn
//              as before it and counts as outdated. Without a chain nothing of this exists.
//   heights (VS.10)   while keepHeights() is on, how high the terrain of the turned view stands at every row of a column
//              (composeColumn's), kept beside the texture: the same composition, one more number of it. front() makes one moment as
//              finely as it was printed, all together and each source alone.
//   marks (VS.13)   setMarks(): where the paint EQs' lines and strokes act (eq_marks.h), blended over a column's texels once it is
//              composed or lit, whatever it was made of: so every view that shows the texture shows them, and heights() know nothing
//              of them.
//   while playing   sync() follows only the stretch given to it (what the writer can have reached since the last look);
//              a look at everything in view, which also tells the store what is on screen, comes every kFullLook seconds.
//
// UI thread. Costs: tests/views/test_visualizer.cpp "visualizer perf", bench/RESULTS.md.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "eq_marks.h"
#include "pq/core/aligned_buffer.h"
#include "pq/dsp/print_store.h"
#include "pq/ui/texture_pool.h"
#include "pq/views/visualizer_port.h"
#include "lane_time.h"
#include "print_compose.h"
#include "row_gain.h"
#include "source_colours.h"
#include "sum_compose.h"

namespace pq::views::visualizer {

// What a source's gain was when it was printed: from `revision` on, until the next entry's (rising).
struct PrintedGain {
  uint32_t revision = 0;
  RowGainPtr gain;  // null: none
  friend bool operator==(const PrintedGain&, const PrintedGain&) = default;
};
using PrintedGains = std::vector<PrintedGain>;
// What a source's gain was in a column printed at `revision`, in `out`. False: that is not known (it is from before the first
// entry, or what was heard while an edit landed): it is drawn as it was printed.
bool gainThen(const PrintedGains* log, uint32_t revision, const RowGain*& out) noexcept;

inline constexpr const char* kAddedName = "Added";

class PrintPicture {
public:
  struct Source {
    uint32_t number = 0;    // in the PrintStore
    uint32_t revision = 1;  // a column printed at a lower one is outdated
    Oklch colour;
    bool dimmed = false;    // another one is hovered
    RowGainPtr now;         // VS.4: what is done to it now
    std::shared_ptr<const PrintedGains> then;  // and what was; null: never anything
    std::shared_ptr<const StillRights> still;  // VS.12: … but not these (visualizer_port.h)
    doc::SideGains over;    // VS.34: power factors for all of it, whenever it was printed: the mixers of the groups it goes through (paint_mixer.h).
                            // In a sum: how much of it is in there, not what an edit made of the sum
    friend bool operator==(const Source&, const Source&) = default;
  };
  // VS.12: what the sources go into, by the numbers of its prints. (kAddedName: what comes out of it only, in the lists.)
  struct Chain {
    static constexpr uint32_t kNone = UINT32_MAX;
    uint32_t gain = kNone;       // After: what it did to all alike (VisualizerChain::gain)
    uint32_t sum = kNone;        // Summed: what is drawn
    uint32_t revision = 1;       // of these two, as Source::revision
    RowGainPtr now;              // its EQs, if they are in these two
    std::shared_ptr<const PrintedGains> then;
    uint32_t added = kNone;      // the source (its number) that comes out of the chain only
    uint32_t after = kNone;      // all that comes out (After, summed or not)
    uint32_t in = kNone;         // the sum of what goes in, to mark what cancels out there; kNone: nothing is marked
    uint32_t inRevision = 1;     // of that one
    std::shared_ptr<const StillRights> still, inStill;  // of `revision` and `inRevision`
    LaneTime late;               // VS.15: the group's Track Delay, where `sum` is what comes out behind it. The picture is where that is
                                 // heard; all the others are from before the delay, and are read that much earlier (now, then: too)
    doc::SideGains sides;        // VS.34: what is done to all there is, the sum itself too, after everything else, where it is not the same on both sides (the
                                 // pan of a group they are in): a mixed column has no pan any more. What is the same comes with setAll
    bool any() const noexcept { return gain != kNone || sum != kNone || in != kNone; }
    friend bool operator==(const Chain&, const Chain&) = default;
  };
  // The stretch of the song in view, as the quads place it: tick `from` is at device x `x0`.
  struct Span {
    double from = 0.0;
    double pxPerTick = 0.0;
    float x0 = 0.0f, x1 = 0.0f;
    double to() const noexcept { return from + static_cast<double>(x1 - x0) / pxPerTick; }
    float x(double tick) const noexcept { return static_cast<float>(static_cast<double>(x0) + (tick - from) * pxPerTick); }
  };
  struct Change {
    double from = 0.0, to = 0.0;  // the ticks whose picture changed (from ≥ to: none)
    bool more = false;            // some of it waits for the next frame
    bool any() const noexcept { return to > from; }
  };
  // Where to look for new prints: nowhere (only what is missing, for a paint), [nearFrom, nearTo), all of the view.
  enum class Look : uint8_t { None, Near, All };

  PrintPicture() = default;
  ~PrintPicture() { drop(); }
  PrintPicture(const PrintPicture&) = delete;
  PrintPicture& operator=(const PrintPicture&) = delete;

  // What is shown: at most 64 sources, the drawn ones only.
  void setSources(std::span<const Source> sources);
  // VS.4b: what is done to all of them together, after all that is done to each (null: nothing).
  void setAll(RowGainPtr now);
  void setChain(Chain chain);
  const Chain& chain() const noexcept { return chain_; }
  bool summed() const noexcept { return chain_.sum != Chain::kNone; }
  // VS.13: which marks are in it, and the EQs whose they are (a dimmed source's are left out by who sets them: pointing at a name
  // leaves that track's). Those are not the gains above: what a dynamic band does is in none of them.
  void setMarks(const EqMarks::What& what);
  void setMarked(std::vector<EqMarks::Layer> eqs);
  const EqMarks::What& marks() const noexcept { return markWhat_; }
  void setMotion(const BandMotion* m);
  // The marks' outlines between two ticks: the pane draws them over the picture, the turned view over its land.
  void outlines(double tick0, double tick1, const std::function<void(const EqMarks::Outline&)>& f) { marking_.outlines(tick0, tick1, f); }
  void outlineOf(doc::DeviceId band, double from, double tick0, double tick1, const std::function<void(const EqMarks::Outline&)>& f) { marking_.outlineOf(band, from, tick0, tick1, f); }
  bool marked() const noexcept { return marking_.any(); }
  void land(double tick0, double tick1, const EqMarks::OnLand& out) { marking_.land(tick0, tick1, out); }
  EqMarks& marking() noexcept { return marking_; }  // tests
  // Forgets every column (another store, a project that was opened).
  void reset();
  // Brings the picture up to date for `span`. Without a pool (no GPU) everything but the texture.
  Change sync(ui::TexturePool* pool, dsp::PrintStore& store, const Span& span, Look look, double nearFrom = 0.0, double nearTo = 0.0);
  // VS.23: the same for a picture of several pieces of the song, as a loop makes one (land_time.h). Each lies in the ring (and in the
  // texture) `shift` columns after its own place, a whole number of tiles: what two of them have in common is there once when they
  // have the same shift, and may not meet when they have not. `near`: where Look::Near looks, ticks of the song.
  struct Piece {
    double from = 0.0, to = 0.0;  // ticks of the song
    int64_t shift = 0;
  };
  Change sync(ui::TexturePool* pool, dsp::PrintStore& store, std::span<const Piece> pieces, double pxPerTick, Look look, std::span<const TickSpan> near);
  std::span<const TickSpan> changes() const noexcept { return changes_; }  // what of each piece the last one changed; of one alone, each place that did
  // VS.48: another stretch of the song is shown: it comes in from `tick` on, first what lies before it, as much a frame as there is time for. (Else
  // what is missing never waits.) there(): where the picture is without a gap; what is outside of it is not drawn.
  void comeFrom(double tick) noexcept { around_ = tick, there_ = {}; }
  const TickSpan& there() const noexcept { return there_; }
  bool comes() const noexcept { return around_.has_value(); }
  // How far a piece has to be moved that goes on `ticks` earlier in the song than the one before it ends, in a picture of `shown` columns:
  // 0 where the ring has room for all that lies between.
  static int64_t shiftFor(double columns, double shown) noexcept;
  static int64_t roomFor(double shown) noexcept { return 2 * static_cast<int64_t>(ringFor(static_cast<int64_t>(std::ceil(shown)) + 3)); }  // and so far apart pieces may lie
  static int64_t tiles(int64_t columns) noexcept { return (columns + kTile - 1) & ~int64_t{kTile - 1}; }  // whole ones, as a shift is
  int64_t ring() const noexcept { return static_cast<int64_t>(ring_.size()); }  // columns: a shift of whole rings is none
  // The piece heights() is asked about, by its shift; every sync() sets it back to 0.
  void lookAt(int64_t shift) noexcept { shift_ = shift; }
  // Draws rows [row0, row1) (row0 at y1, the bottom) of the span it was synced for into [span.x0, span.x1] × [y0, y1], the strokes' layer
  // over them.
  void draw(ui::DrawList& dl, const Span& span, float y0, float y1, double row0, double row1) const;
  // That layer alone (eq_marks.h "Flat"), as strong as `alpha`: tick and row are at `at`, straight between the corners of a few parts.
  void drawStrokes(ui::DrawList& dl, const Span& span, double row0, double row1, float alpha, const std::function<ui::Vec2(double, double)>& at) const;
  // The stretches of the span no shown source was ever printed in: f(tick0, tick1), in order.
  template <class F>
  void unprinted(const Span& span, F&& f) const {
    stretches(span, [&](int64_t n) { return !printed(n) && !(around_ && (ring_.empty() || at(n).node != n)); }, f);  // (what is still to come: nobody knows yet)
  }
  // Those some shown source's print is older in than its track's last edit.
  template <class F>
  void outdated(const Span& span, F&& f) const {
    stretches(span, [&](int64_t n) { return !ring_.empty() && at(n).node == n && at(n).outdated; }, f);
  }
  // ---- VS.10: the turned view ----
  // From now on heights() of what is composed. What was composed without them is composed again as after an edit.
  void keepHeights(bool on);
  // VS.43: another tilt of them. The columns' heights are made again as after an edit, spread over frames; nothing is analysed or read anew.
  void setSlope(float slope);
  const RowHeights& high() const noexcept { return by_; }
  // Of column `node` (columnTicks() each), kRows of them, 0 … 65535; null: not composed yet.
  const uint16_t* heights(int64_t node) const noexcept {
    return !ring_.empty() && at(node).node == node && at(node).high ? heights_.data() + slotOf(node) * kRows : nullptr;
  }
  // … and whose colour each of them has, before brightness, chroma and marks (RGB8; where the height is 0: anything).
  const uint32_t* colours(int64_t node) const noexcept {
    if (heights(node) == nullptr) return nullptr;
    const AlignedBuffer<uint32_t>& of = at(node).mixed ? mixColours_ : colours_;
    return of.empty() ? nullptr : of.data() + slotOf(node) * kRows;
  }
  double columnTicks() const noexcept { return level_ < 0 ? 0.0 : nodeTicks(); }
  ui::TextureId texture() const noexcept { return texture_; }
  uint32_t lines() const noexcept { return static_cast<uint32_t>(ring_.size()); }  // of the texture's ring, without its two spare ones
  size_t sources() const noexcept { return shown_.size(); }
  // The moment `tick`: the heights of all together in `sum`, and in `each` (kRows a source, in setSources' order) of every one
  // alone. Where nothing of a source is printed yet: its newest column at most `hold` ticks before. Returns the tick up to
  // which anything is printed (below 0: nothing is, that near). summed(): `sum` is the sum's own, and `each` how much of its
  // colour is the source's (65535: all).
  // VS.31: a pass of the song that is being heard. The print of a place it has not come to is an earlier pass's, and so it is, for
  // the time the analysis takes, right at the playhead (PrintStore::View::head).
  struct Pass {
    double from = 0.0, now = 0.0;  // the song's ticks where it began, and now
    double end = std::numeric_limits<double>::infinity();  // where the song goes back to `from`
    double beside = 0.0;           // as far as this the writer may be from now
    bool over = false;             // the song went on elsewhere since: what the writer has left is all there
  };
  // With a pass: only what it has printed.
  double front(dsp::PrintStore& store, double tick, double hold, uint16_t* sum, uint16_t* each, const Pass* pass = nullptr);
  // Up to which tick a pass has printed all sources that are being printed (one that is `hold` behind the others is not); its `from`: nothing
  // yet. Below 0: nobody follows what is played (PrintStore::follow).
  double heard(dsp::PrintStore& store, const Pass& pass, double hold) const;

  int level() const noexcept { return level_; }
  // The grid column `column` (at this level) is composed as its source is now (tests).
  bool upToDate(int64_t column) const noexcept { return !ring_.empty() && at(column).node == column && at(column).looks == looks_ && at(column).lit; }
  // How many dB row `row` of `s`, printed at `revision`, is drawn over what was printed there, over the ticks [t0, t1).
  // `pan`: that of the cell; `over`: overOf().
  float changeDb(const Source& s, uint32_t revision, double t0, double t1, uint32_t row, float pan, const doc::SideGains& over);
  // What the chain does to a source there, by its prints in the grid columns [c0, c1), dB; what it does to the two sides since is in `sides`, unless it is
  // the same. To the sum: its EQ's edits since.
  float chainDb(const dsp::PrintStore& store, const dsp::PrintStore::View& view, int64_t c0, int64_t c1, uint32_t row, doc::SideGains& sides);
  float sumChangeDb(uint32_t revision, double t0, double t1, uint32_t row, float pan);
  // What is done to source `s` beside what was edited since it was printed. `sides`: the chain's, for who goes through it.
  doc::SideGains overOf(const Source& s, const doc::SideGains& sides) const noexcept { return s.number != chain_.added ? s.over * chain_.sides * sides : s.over * chain_.sides; }
  // How many dB less comes out of the sum than goes in, where that is shown (Chain::in): the most of the patch around row `row` at the grid
  // column `column` of the prints. Nothing: it is not marked there.
  std::optional<float> cancelled(dsp::PrintStore& store, int64_t column, uint32_t row);
  // No patch of it is shorter than this, device px.
  void setLeastPatch(float px) noexcept { leastPatchPx_ = px; }
  // How many columns of `ticks` each the prints of what goes into the sum are read before the place `tick` in the picture.
  int64_t earlier(double tick, double ticks) const noexcept { return chain_.late.none() ? 0 : std::llround((tick - chain_.late.lane(tick)) / ticks); }
  struct Stats {
    uint64_t columns = 0, cells = 0, uploads = 0, fullLooks = 0;  // composed; what that took (composeColumn); …
    uint64_t lit = 0;  // columns lit again without composing them (setAll)
  };
  const Stats& stats() const noexcept { return stats_; }
  bool hasTexture() const noexcept { return texture_ != 0; }
  size_t strokeColumns() const noexcept { return laidCount_; }  // … of the ring that have something in the strokes' layer

  static constexpr uint32_t kFrameCells = 240u << 10;  // cells a look recolours at most (about 3 ms)

  // VS.23: a point is dragged here (a tick of a Piece with this shift) while a frame is short: every look recolours what is around it, and
  // of the rest, in turn, kHurriedCells. Null: no hurry.
  struct Hand {
    double tick = 0.0;
    int64_t shift = 0;
  };
  void hurry(std::optional<Hand> hand) noexcept { hand_ = hand; }
  // The look that follows is one of the frame at that time: what comes in is rationed by the frame, however often one looks in it.
  // Long after keepHeights(false) it gives back what that left.
  void inFrame(double now) noexcept {
    again_ = now == frameAt_, frameAt_ = now;
    if (high_) flatAt_ = now;
    else if (!heights_.empty() && now - flatAt_ > kHeightsKept) dropHeights();
  }
  static constexpr double kHeightsKept = 30.0;  // s
  static constexpr uint32_t kAskAgain = 60;     // looks until a texture that was refused is asked for again: about a second
  size_t heightBytes() const noexcept { return heights_.capacity() * sizeof(uint16_t) + colours_.size() * sizeof(uint32_t); }  // tests
  static constexpr uint32_t kHurriedCells = 45u << 10;
  static constexpr uint32_t kComingCells = 48u << 10;   // … of a stretch that comes in (comeFrom), a frame: some 190 columns of 16 sources, 1 to 1.5 ms

private:
  static constexpr uint32_t kTile = 64;         // columns composed together
  static constexpr int64_t kAroundHand = kTile;  // columns from a tile's middle to the hand: its own tile and the nearer one beside it
  static constexpr uint32_t kColumnCells = 60;  // what a column costs beside its cells
  static constexpr uint32_t kRatioCells = 20;   // a gain made for one column, beside what the RowGain says
  static constexpr uint32_t kLightCells = 20;   // lighting a mixed column
  struct Column {
    int64_t node = -1;      // which column of the song is there
    uint32_t stamp = 0;     // the store's stamp when it was composed
    uint32_t looks = 0;     // looks_ then
    uint64_t current = 0;   // the sources (their places) printed there, sound or silence, that are not outdated
    uint64_t old = 0;       // and those that are
    uint64_t sound = 0;     // those something of sounds there
    bool printed = false;
    bool outdated = false;  // some source's is
    bool mixed = false;     // its mix is kept
    bool lit = true;        // … and shown as all_ has it
    bool high = false;      // its heights are there
    uint32_t did = 0;       // VS.13: EqMarks::did as it is marked
  };
  struct Shown {
    Source source;
    alignas(32) std::array<float, 2 * 4 * kRowGroups> colour{};  // PrintLayer::colour, current and outdated
    alignas(32) std::array<float, 2 * 4 * kRowGroups> blend{};   // the same as SumMixer mixes them
    const float* gain = nullptr;  // the same for all rows: dimmed, and Source::over as it is for the middle
    int16_t lo = 0, hi = 0;       // of 0.5 dB: what it lies between
    AlignedBuffer<float> table;   // `gain`, where it is not one of the two that most have
    // VS.4: now / then, one per `then` met.
    struct Ratio {
      const RowGain* then = nullptr;
      std::unique_ptr<AlignedBuffer<float>> table;  // null: it moves. With `sides`, Source::over and the dimming, all for the middle
      doc::SideGains sides;                         // the edits of its mixer
      int16_t lo = 0, hi = 0;
      uint64_t lost = 0;  // GainRatio's
    };
    std::vector<Ratio> ratios;
    alignas(32) std::array<float, 4 * kRowGroups> patched{};  // `colour` with the groups of `patch` outdated
    uint64_t patch = 0;
  };
  double nodeTicks() const noexcept { return static_cast<double>(dsp::PrintStore::kColumnTicks) * dsp::PrintStore::span(static_cast<uint32_t>(level_)); }
  static size_t ringFor(int64_t columns) noexcept { return std::bit_ceil(static_cast<size_t>(std::max<int64_t>(columns + kTile, 1024))); }
  size_t slotOf(int64_t node) const noexcept { return static_cast<size_t>(node + shift_) & (ring_.size() - 1); }
  Column& at(int64_t node) noexcept { return ring_[slotOf(node)]; }
  const Column& at(int64_t node) const noexcept { return ring_[slotOf(node)]; }
  uint16_t* heightsAt(int64_t node) noexcept { return high_ ? heights_.data() + slotOf(node) * kRows : nullptr; }
  bool printed(int64_t node) const noexcept { return !ring_.empty() && at(node).node == node && at(node).printed; }
  // The stretches of columns `is` holds for: f(tick0, tick1), in order.
  template <class P, class F>
  void stretches(const Span& span, P&& is, F&& f) const {
    if (level_ < 0) return;
    const double node = nodeTicks();
    const auto end = static_cast<int64_t>(std::ceil(span.to() / node));
    int64_t open = -1;
    for (int64_t n = std::max<int64_t>(0, static_cast<int64_t>(std::floor(span.from / node))); n <= end; ++n) {
      const bool in = n < end && is(n);
      if (in && open < 0) open = n;
      if (!in && open >= 0) f(static_cast<double>(open) * node, static_cast<double>(n) * node), open = -1;
    }
  }
  void makeColours(Shown& s) const;
  // Whether something of column `node` is from before an edit that changed it there; `printed`: the oldest revision in it.
  bool outdatedIn(const dsp::PrintStore::View& view, uint32_t number, uint32_t printed, uint32_t revision, const StillRights* still, int64_t node) const noexcept;
  bool mixes() const noexcept { return all_ != nullptr || summed(); }  // columns go through a mix
  void unmix();
  void renewAll(const TickSpan& span) noexcept;
  void renew(size_t source, const TickSpan& span, bool silence = false) noexcept;
  void remark();  // what is marked may be something else
  // What the edits do to source `i` over the ticks [t0, t1), printed at `revision`, in `y` (from Shown::gain on), as it is for a cell in the middle; the
  // groups of rows it cannot be told for are added to `lost`. `sides`: those of its mixer, which are in there. Returns what it took, in cells.
  uint32_t editsAt(size_t i, uint32_t revision, double t0, double t1, PrintLayer& y, doc::SideGains& sides, uint64_t& lost);
  // … and all that is done to it, for each cell where it lies: `over` beside the edits (of which Shown::gain has Source::over, but in a sum nothing).
  uint32_t gainAt(size_t i, uint32_t revision, double t0, double t1, const int8_t* pans, const doc::SideGains& over, PrintLayer& y, uint64_t& lost);
  // The same for a coarse column whose parts were heard through different EQs, each with the factor of its own (its revision
  // is that of the oldest). 0: they were not, or it cannot be told (the fine columns were dropped).
  uint32_t partsAt(const dsp::PrintStore& store, const dsp::PrintStore::View& view, size_t i, int64_t node, const doc::SideGains& over, PrintLayer& y, uint64_t& lost);
  // Of a sum's part `i`: what is done to it beside its edits (overOf), in `part`. What of that has to be in its gain as well: an edit is what that is over this.
  doc::SideGains besideOf(size_t i, const int8_t* pans, const doc::SideGains& over, SumMixer::Part& part);
  uint64_t changedIn(const dsp::PrintStore::View& view, int64_t first, int64_t last) const;
  uint32_t compose(const dsp::PrintStore& store, const dsp::PrintStore::View& view, int64_t first, uint64_t todo, uint32_t stamp);
  // The texels of a mixed column, at `place` of the tile. Returns what it took, in cells.
  uint32_t light(int64_t node, size_t place);
  // VS.12: the prints beside the sources': their places after them in levels_ and the like.
  enum : size_t { kGain, kSum, kIn, kBeside };
  uint32_t numberOf(size_t i) const noexcept {
    const size_t k = i - std::min(i, shown_.size());
    return i < shown_.size() ? shown_[i].source.number : k == kGain ? chain_.gain : k == kSum ? chain_.sum : chain_.in;
  }
  // ... of print `i` for the column `node`: the same for all of a tile, and nothing for the sum itself.
  int64_t earlierOf(size_t i, int64_t node) const noexcept {
    return i == shown_.size() + kSum ? 0 : earlier(static_cast<double>((node & ~int64_t{kTile - 1}) + kTile / 2) * nodeTicks(), nodeTicks());
  }
  // Where in the picture a stretch of theirs is, with room for whole columns.
  TickSpan drawnAt(const TickSpan& s) const noexcept;
  // The factor its EQs' edits since `revision` are, kRows of them, and its mixer's. False: it was not edited.
  bool chainRatio(uint32_t revision, double t0, double t1, float* out, doc::SideGains& sides);
  // What the chain did to all alike there: a column of its print and the edits since, in chained_ and, where they are not the same on both sides, in
  // `sides`. False: it is not known.
  bool chainGain(const dsp::PrintStore& store, const uint8_t* levels, uint32_t revision, double t0, double t1, doc::SideGains& sides);
  uint32_t chainOn(size_t i, PrintLayer& y);
  uint32_t mixSum(const dsp::PrintStore& store, std::span<const SumMixer::Part> parts, const uint8_t* whole, const int8_t* pans, uint32_t revision,
                  bool chained, double t0, double t1, uint16_t* levels, uint32_t* colours, float* shares);
  uint32_t marksOf(const dsp::PrintStore& store, const dsp::PrintStore::View& view, int64_t node, int64_t from);  // (from: the column of the prints)
  void upload(ui::TextureId to, const uint32_t* texels, int64_t first, uint64_t todo);
  void lay(int64_t first, uint64_t todo, uint64_t strokes);
  // The columns of `texture` in the span, `parts` × `parts` quads each time the ring goes round.
  void quads(ui::DrawList& dl, ui::TextureId texture, const Span& span, double row0, double row1, int parts, float alpha, const std::function<ui::Vec2(double, double)>& at) const;
  void drop() noexcept;
  void dropHeights() noexcept;

  std::vector<Shown> shown_;
  RowGainPtr all_;
  EqMarks::What markWhat_;
  std::vector<EqMarks::Layer> markLayers_;
  EqMarks marking_;
  const BandMotion* motion_ = nullptr;
  std::array<uint64_t, 2> motionSeen_{};  // its stamp at the last look nearby, and at the last one at everything
  AlignedBuffer<uint16_t> mixLevels_;   // the ring's mixed columns, kRows each (mixColumn), while there is all_
  AlignedBuffer<uint32_t> mixColours_;
  int64_t shift_ = 0;          // of the piece that is worked on
  struct Tile {
    int64_t first = 0, from = 0, to = 0;  // its first column; those of them that are wanted
    size_t piece = 0;
  };
  std::vector<Tile> tiles_;    // sync()
  std::vector<std::pair<int64_t, int64_t>> looked_;
  std::vector<TickSpan> changes_;
  std::optional<Hand> hand_;   // hurry()
  double frameAt_ = -1.0;      // inFrame()
  bool again_ = false;         // … and that has been looked in before
  uint32_t came_ = 0;          // cells of what comes in that were composed in it
  std::optional<double> around_;             // comeFrom(), until all of it is there
  TickSpan there_ = TickSpan::all();
  int64_t resume_ = -1;        // the tile the last look had no more time for, by its place in the ring's row (−1: it was through)
  uint32_t looks_ = 1;         // rises when every column's looks changed
  std::vector<Column> ring_;   // a power of two
  int level_ = -1;
  std::shared_ptr<ui::TexturePool> pool_;
  ui::TextureId texture_ = 0;
  uint32_t textureColumns_ = 0;
  uint32_t refused_ = 0;       // looks left until kAskAgain is over
  AlignedBuffer<uint32_t> texels_;  // a tile's
  // VS.17: what Flat lays over it for the strokes: as large, there from the first stroke on, empty but where one is.
  ui::TextureId strokes_ = 0;
  AlignedBuffer<uint32_t> layer_;   // a tile's
  std::vector<uint8_t> laid_;       // of the ring's columns: something is there
  size_t laidCount_ = 0;
  std::vector<const uint8_t*> levels_;  // per source, kTile: the column's levels (null: nothing there)
  std::vector<const int8_t*> pans_;     // … and pans
  std::vector<uint8_t> outdated_;       // the same shape
  std::vector<uint32_t> printedAt_;     // the same shape
  GainRatio ratio_;
  AlignedBuffer<float> moved_;          // per source: the gain of the column being composed, then room for another one
  AlignedBuffer<float> beside_;         // per source: SumMixer::Part::beside, while one is panned
  std::vector<PrintLayer> layers_;
  bool high_ = false;
  double flatAt_ = 0.0;             // the last frame with high_
  std::vector<uint16_t> heights_;   // kRows a column of the ring, from the first keepHeights(true) on
  AlignedBuffer<uint32_t> colours_;  // … of those that go through no mix (else mixColours_)
  Chain chain_;
  SumMixer mixer_;
  std::vector<SumMixer::Part> sumParts_;
  AlignedBuffer<float> chained_;       // chainGain's; its ratio; the ratio of the sum
  RowHeights by_;
  AlignedBuffer<SumMixer::Patch> marks_;  // of the ring's columns, kRows each, while they are wanted
  // SumMixer::lost() of coarse columns, for the columns composed together, by their number.
  struct Lost {
    int64_t at = INT64_MIN;
    std::array<uint8_t, kRows> rows{};
  };
  static constexpr size_t kLostKept = 32, kMostBefore = 15;
  std::vector<Lost> lost_;
  float leastPatchPx_ = 8.0f;
  int patchBefore_ = 0;  // so many coarse columns before one are still in its patch
  void forgetLost() noexcept { for (Lost& l : lost_) l.at = INT64_MIN; }
  uint32_t lostLevel() const noexcept { return std::max(SumMixer::kLostLevel, static_cast<uint32_t>(std::max(0, level_))); }
  const uint8_t* lostAt(const dsp::PrintStore& store, const dsp::PrintStore::View& view, int64_t at, uint32_t& cells);
  uint32_t lostOf(const dsp::PrintStore& store, const dsp::PrintStore::View& view, int64_t at, uint8_t* out, float* down);
  std::vector<size_t> sumPlaces_;      // front(): whose the parts are
  AlignedBuffer<float> shares_;
  std::vector<uint32_t> scratch_;   // texels nobody sees, and a mix (front)
  std::vector<uint16_t> frontMix_;
  AlignedBuffer<uint8_t> parts_;        // per source: the levels partsAt made
  AlignedBuffer<float> partSums_;
  Stats stats_;
};

}  // namespace pq::views::visualizer
