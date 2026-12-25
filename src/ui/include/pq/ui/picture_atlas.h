#pragma once

// LOD.1: colour pictures of small things (the circuit view's blocks), kept on the GPU with their own smaller copies (mips) and drawn as one
// textured quad each. TileAtlas keeps one-colour coverage rasterised by the CPU; this one keeps premultiplied RGBA drawn by the GPU.
//
// A picture starts as a MASTER: a recording (DrawList) at one fixed size, drawn into a scratch texture, halved there as often as needed (2 x 2
// box), and only the levels asked for are copied into a page. So a picture stored small and the same one stored large hold the SAME texels at
// every level they both have: exchanging one for the other cannot be seen. That is the whole point; never draw a master at the size it is
// stored at (hinted text and hairlines come out different at every size).
//
// This class is the bookkeeping: slots, eviction, the frame's jobs. It owns no Vulkan object; the renderer does (Renderer::pictures(),
// renderer_pictures.cpp): the page images (Renderer::colorFormat(), kPictureLevels mips) and the scratch image, made with the first picture.
// upload() takes the jobs asked for since the last frame, recordTransfers() carries them out after the frame's glyph and texture copies and ahead
// of its draws: a picture may be drawn from in the frame it was asked for in. Every fresh slot is cleared with its gutter, the masters are drawn
// into the cleared scratch and halved there, then come moves() and stores() in any order (nothing a move reads is written in the same frame).
// A master may show pictures itself: as they were before this frame's jobs.
//
// Drawing one: BlendMode::Premultiplied, picturePageTexture(slot.page), white. The sampler is linear, mipmapped, with kPictureBias.
//
// Layout: slots are aligned to kPictureAlign texels and at least as far apart, one texel of the smallest stored level: linear sampling at a
// picture's edge reads its transparent gutter at every level, never a neighbour. UI thread only. Without a renderer (CPU tests) call clearJobs()
// and beginFrame() once a frame where upload() would.

#include <cstdint>
#include <span>
#include <vector>

#include "pq/ui/draw_list.h"

namespace pq::ui {

inline constexpr uint32_t kPicturePageSize = 2048;
inline constexpr uint32_t kPictureLevels = 4;  // a picture's own size and three halvings: 8 times further out before it is stored anew
inline constexpr uint32_t kPictureAlign = 1u << (kPictureLevels - 1);
// Of the sampler, in levels: half a level finer than exact keeps small text legible (0 is visibly soft).
inline constexpr float kPictureBias = -0.5f;

class PictureAtlas {
public:
  explicit PictureAtlas(uint32_t maxPages = 3, uint32_t pageSize = kPicturePageSize, uint32_t scratchSize = kPicturePageSize);

  // A picture; stale once it was evicted or released (valid() false).
  struct Picture {
    uint32_t index = UINT32_MAX, generation = 0;
    bool operator==(const Picture&) const = default;
  };
  // Where it is: [x, x + w) x [y, y + h) on `page` at its own size (what was asked for, rounded up to kPictureAlign, transparent beyond it).
  struct Slot {
    uint32_t page = 0, x = 0, y = 0, w = 0, h = 0;
  };

  // Draws `recording` (0 … w, 0 … h, in master pixels) and stores its halvings `level` … `level + kPictureLevels - 1`. Not valid(): no room
  // among pages full of pictures used this frame (store it smaller), or the scratch is full (scratchFull(): again next frame). The recording is
  // copied; the textures it shows have to live until the frame's upload(), as those of the frame's own lists do.
  Picture draw(const DrawList& recording, uint32_t w, uint32_t h, uint32_t level);
  // Stores `from` anew from its level `by` on (1 … kPictureLevels - 1), without drawing: what a picture far too large for its use becomes.
  // `from` stays; release it afterwards. Not valid() for one drawn this very frame (nothing to copy yet).
  Picture shrink(Picture from, uint32_t by);

  bool valid(Picture p) const noexcept { return p.index < slots_.size() && slots_[p.index].generation == p.generation && slots_[p.index].used; }
  const Slot& slot(Picture p) const noexcept { return slots_[p.index].at; }
  void touch(Picture p) noexcept {
    if (valid(p)) slots_[p.index].stamp = frame_;
  }
  void release(Picture p) noexcept;
  bool scratchFull() const noexcept { return scratchFull_; }
  // Whether draw() would find room in the scratch: asked before the recording is made.
  bool scratchHas(uint32_t w, uint32_t h, uint32_t level) const noexcept {
    uint32_t x, y;
    return scratchPlace(w, h, level, x, y);
  }
  float uvScale() const noexcept { return 1.0f / static_cast<float>(pageSize_); }

  // --- renderer side: the frame's jobs ---
  // From the scratch, [x, x + w) x [y, y + h) in master pixels (whole texels of every level copied): its level (level + k), k < kPictureLevels,
  // to level k of `to`.
  struct Store {
    uint32_t x, y, w, h, level;
    uint32_t slot;
    Slot to;
  };
  // From level (by + k) of `from` to level k of `to`; the levels `from` has not are halved from the last one it has.
  struct Move {
    Slot from;
    uint32_t by;
    uint32_t slot;
    Slot to;
  };
  const DrawList& masters() const noexcept { return masters_; }  // every master of the frame, clipped to its place in the scratch
  std::span<const Store> stores() const noexcept { return stores_; }
  std::span<const Move> moves() const noexcept { return moves_; }
  bool hasJobs() const noexcept { return !stores_.empty() || !moves_.empty(); }
  void clearJobs() noexcept;
  // No pictures from now on (the renderer is gone, or has no memory for them): every one held is stale, draw() and shrink() give none.
  void close() noexcept;
  bool closed() const noexcept { return closed_; }
  void beginFrame() noexcept { ++frame_; }
  uint64_t frame() const noexcept { return frame_; }

  uint32_t pageSize() const noexcept { return pageSize_; }
  uint32_t scratchSize() const noexcept { return scratchSize_; }
  uint32_t pageCount() const noexcept { return static_cast<uint32_t>(pages_.size()); }
  // 4 bytes a texel, and a third more for the smaller levels.
  size_t gpuBytes() const noexcept { return pages_.size() * pageBytes(); }
  size_t pageBytes() const noexcept;
  // Largest slot side.
  uint32_t maxSide() const noexcept { return pageSize_ - 2 * kPictureAlign; }
  struct Stats {
    uint64_t draws = 0, shrinks = 0, evictions = 0, failures = 0;
    uint64_t live = 0;  // pictures held
  };
  const Stats& stats() const noexcept { return stats_; }

private:
  struct Span {
    uint32_t x, w;
  };
  struct Shelf {
    uint32_t y, h;            // with the gutter
    std::vector<Span> free;   // sorted by x, never touching
  };
  struct Page {
    std::vector<Shelf> shelves;
    uint32_t nextY = kPictureAlign;
    uint32_t live = 0;        // slots whose room is taken
  };
  struct Entry {
    Slot at;
    uint32_t shelf = 0;
    uint32_t generation = 0;
    uint64_t stamp = 0;
    bool used = false;
  };
  bool scratchPlace(uint32_t w, uint32_t h, uint32_t level, uint32_t& x, uint32_t& y) const noexcept;
  bool place(uint32_t w, uint32_t h, Slot& at, uint32_t& shelf);
  bool placeIn(uint32_t page, uint32_t w, uint32_t h, bool taller, Slot& at, uint32_t& shelf);
  Picture allocate(uint32_t w, uint32_t h);
  void giveBack(uint32_t index) noexcept;  // the slot's room, and its index
  bool evict();                            // about a quarter of what this frame has not used, the oldest first; false: nothing left to take

  uint32_t maxPages_, pageSize_, scratchSize_;
  std::vector<Page> pages_;
  std::vector<Entry> slots_;
  std::vector<uint32_t> freeSlots_, order_, released_;  // released_: of this frame, given back after its jobs
  uint64_t frame_ = 1;
  uint32_t sx_ = 0, sy_ = 0, sb_ = 0;  // the scratch's packing, one frame long: the next free column, the row's top, the lowest texel used
  bool scratchFull_ = false, closed_ = false;
  DrawList masters_;
  std::vector<Store> stores_;
  std::vector<Move> moves_;
  Stats stats_;
};

}  // namespace pq::ui
