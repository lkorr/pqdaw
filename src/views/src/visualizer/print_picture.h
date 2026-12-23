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
//              (kFrameCells a look); what is missing never waits.
//   while playing   sync() follows only the stretch given to it (what the writer can have reached since the last look);
//              a look at everything in view, which also tells the store what is on screen, comes every kFullLook seconds.
//
// UI thread. Costs: tests/views/test_visualizer.cpp "visualizer perf", bench/RESULTS.md.

#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

#include "pq/core/aligned_buffer.h"
#include "pq/dsp/print_store.h"
#include "pq/ui/texture_pool.h"
#include "print_compose.h"
#include "source_colours.h"

namespace pq::views::visualizer {

class PrintPicture {
public:
  struct Source {
    uint32_t number = 0;    // in the PrintStore
    uint32_t revision = 1;  // its track's current one
    Oklch colour;
    bool dimmed = false;    // another one is hovered
    friend bool operator==(const Source&, const Source&) = default;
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
  // Forgets every column (another store, a project that was opened).
  void reset();
  // Brings the picture up to date for `span`. Without a pool (no GPU) everything but the texture.
  Change sync(ui::TexturePool* pool, dsp::PrintStore& store, const Span& span, Look look, double nearFrom = 0.0, double nearTo = 0.0);
  // Draws rows [row0, row1) (row0 at y1, the bottom) of the span it was synced for into [span.x0, span.x1] × [y0, y1].
  void draw(ui::DrawList& dl, const Span& span, float y0, float y1, double row0, double row1) const;
  // The stretches of the span no shown source was ever printed in: f(tick0, tick1), in order.
  template <class F>
  void unprinted(const Span& span, F&& f) const {
    stretches(span, [&](int64_t n) { return !printed(n); }, f);
  }
  // Those some shown source's print is older in than its track's last edit.
  template <class F>
  void outdated(const Span& span, F&& f) const {
    stretches(span, [&](int64_t n) { return !ring_.empty() && at(n).node == n && at(n).outdated; }, f);
  }
  int level() const noexcept { return level_; }
  struct Stats {
    uint64_t columns = 0, cells = 0, uploads = 0, fullLooks = 0;  // composed; what that took (composeColumn); …
  };
  const Stats& stats() const noexcept { return stats_; }
  bool hasTexture() const noexcept { return texture_ != 0; }

  static constexpr uint32_t kFrameCells = 240u << 10;  // cells a look recolours at most (about 3 ms)

private:
  static constexpr uint32_t kTile = 64;         // columns composed together
  static constexpr uint32_t kColumnCells = 60;  // what a column costs beside its cells
  struct Column {
    int64_t node = -1;      // which column of the song is there
    uint32_t stamp = 0;     // the store's stamp when it was composed
    uint32_t looks = 0;     // looks_ then
    uint64_t current = 0;   // the sources (their places) it shows that are not outdated
    bool printed = false;
    bool outdated = false;  // some source's is
  };
  struct Shown {
    Source source;
    alignas(32) std::array<float, 2 * 4 * kRowGroups> colour{};  // PrintLayer::colour, current and outdated
    const float* gain = nullptr;
    int8_t steps = 0;  // of 0.5 dB: what it is
  };
  double nodeTicks() const noexcept { return static_cast<double>(dsp::PrintStore::kColumnTicks) * dsp::PrintStore::span(static_cast<uint32_t>(level_)); }
  Column& at(int64_t node) noexcept { return ring_[static_cast<size_t>(node) & (ring_.size() - 1)]; }
  const Column& at(int64_t node) const noexcept { return ring_[static_cast<size_t>(node) & (ring_.size() - 1)]; }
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
  uint64_t changedIn(const dsp::PrintStore::View& view, int64_t first, int64_t last) const;
  uint32_t compose(const dsp::PrintStore::View& view, int64_t first, uint64_t todo, uint32_t stamp);
  void upload(int64_t first, uint64_t todo);
  void drop() noexcept;

  std::vector<Shown> shown_;
  uint32_t looks_ = 1;         // rises when every column's looks changed
  std::vector<Column> ring_;   // a power of two
  int level_ = -1;
  std::shared_ptr<ui::TexturePool> pool_;
  ui::TextureId texture_ = 0;
  uint32_t textureColumns_ = 0;
  AlignedBuffer<uint32_t> texels_;  // a tile's
  std::vector<const uint8_t*> levels_;  // per source, kTile: the column's levels (null: nothing there)
  std::vector<uint8_t> outdated_;       // the same shape
  std::vector<PrintLayer> layers_;
  Stats stats_;
};

}  // namespace pq::views::visualizer
