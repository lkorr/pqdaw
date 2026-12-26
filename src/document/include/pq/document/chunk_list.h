#pragma once

// AQ.26: an immutable list in chunks that versions share (Project::wires; NoteSeq does the same for a clip's notes).
//
// The elements lie in chunks of at most kMaxChunk, each one immutable heap array shared by every list that contains it.
// An edit copies the chunks it touches and the directory (24 B per chunk): moving the depth of one of 4,000 wires
// (152 B each) copies about 8 KB, not 600 KB, and an undo step keeps no more than that.
//
// Why 32: the copy is `152 c + 24 · 4000 / c` bytes for chunks of c wires, least near c = 25.
//
// Reading is a vector's: range-for (one compare per element, one step of the directory per chunk), size, front, back
// and an index (a directory lookup: walk with an iterator where every element is read). The addresses of a list's
// elements are stable while it, or any list sharing the chunk, lives — but they are NOT in list order from one chunk to
// the next: order elements by id, never by address.
//
// `T` has an `id` with a strict order. with() and find() need the list sorted by it; the constructor keeps the order given.
// Not RT code: the audio thread never sees the document.

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace pq::doc {

template <class T>
class ChunkList {
public:
  using value_type = T;
  using Id = decltype(T::id);
  static constexpr uint32_t kMaxChunk = 32;
  // A chunk below this is joined with a neighbour when both fit in one (no tail of tiny chunks after many deletes): the
  // chunks are at most size / 8 + 1.
  static constexpr uint32_t kMinChunk = 8;

  struct Chunk {
    std::shared_ptr<const T[]> items;
    uint32_t first = 0;  // the index of its first element in the list
    uint32_t count = 0;
    std::span<const T> span() const noexcept { return {items.get(), count}; }
  };

  class const_iterator {
  public:
    using iterator_category = std::forward_iterator_tag;
    using value_type = T;
    using difference_type = std::ptrdiff_t;
    using pointer = const T*;
    using reference = const T&;

    const_iterator() noexcept = default;
    reference operator*() const noexcept { return *at_; }
    pointer operator->() const noexcept { return at_; }
    const_iterator& operator++() noexcept {
      if (++at_ == stop_) enter(chunk_ + 1);  // (the last chunk is followed by an empty one: the end)
      return *this;
    }
    const_iterator operator++(int) noexcept {
      const_iterator t = *this;
      ++*this;
      return t;
    }
    friend bool operator==(const const_iterator& a, const const_iterator& b) noexcept { return a.at_ == b.at_; }

  private:
    friend class ChunkList;
    explicit const_iterator(const Chunk* c) noexcept { enter(c); }
    void enter(const Chunk* c) noexcept {
      chunk_ = c;
      at_ = c->items.get();
      stop_ = at_ + c->count;
    }
    const T* at_ = nullptr;  // null: the end
    const T* stop_ = nullptr;
    const Chunk* chunk_ = nullptr;
  };
  using iterator = const_iterator;

  ChunkList() noexcept = default;
  // The elements in the order given (explicit: a function handed a working list by mistake would point into a copy).
  explicit ChunkList(std::vector<T> items) {
    Builder b(items.size() / kMaxChunk + 2);
    b.run = std::move(items);
    *this = b.take();
  }

  size_t size() const noexcept { return dir_.empty() ? 0 : dir_.back().first; }
  bool empty() const noexcept { return dir_.empty(); }
  const_iterator begin() const noexcept { return dir_.empty() ? const_iterator() : const_iterator(dir_.data()); }
  const_iterator end() const noexcept { return const_iterator(); }
  const T& front() const noexcept { return (*this)[0]; }
  const T& back() const noexcept { return (*this)[size() - 1]; }
  const T& operator[](size_t i) const noexcept {
    assert(i < size());
    size_t c = i / kMaxChunk;  // never past its chunk, and the chunk itself while those before it are full
    if (i >= dir_[c + 1].first)
      c = static_cast<size_t>(std::upper_bound(dir_.begin() + static_cast<std::ptrdiff_t>(c) + 1, dir_.end(), i,
                                               [](size_t x, const Chunk& k) { return x < k.first; }) -
                              dir_.begin()) - 1;
    return dir_[c].items[static_cast<std::ptrdiff_t>(i - dir_[c].first)];
  }
  // The chunks in order (tests: what two versions share).
  std::span<const Chunk> chunks() const noexcept { return {dir_.data(), dir_.empty() ? 0 : dir_.size() - 1}; }
  // A working copy to edit freely.
  std::vector<T> vec() const {
    std::vector<T> v;
    v.reserve(size());
    for (const Chunk& c : chunks()) v.insert(v.end(), c.items.get(), c.items.get() + c.count);
    return v;
  }

  // The element with this id, or nullptr. O(log size).
  const T* find(Id id) const noexcept {
    const std::span<const Chunk> cs = chunks();
    const auto c = std::partition_point(cs.begin(), cs.end(), [&](const Chunk& k) { return k.items[k.count - 1].id < id; });
    if (c == cs.end()) return nullptr;
    const std::span<const T> s = c->span();
    const auto it = std::partition_point(s.begin(), s.end(), [&](const T& x) { return x.id < id; });
    return !(id < it->id) ? &*it : nullptr;
  }

  // The list with each of `put` (any order, no id twice) in place of the element with its id, or at its place when
  // there is none. Shares every chunk none of them falls into.
  ChunkList with(std::vector<T> put) const {
    const auto byId = [](const T& a, const T& b) { return a.id < b.id; };
    if (!std::is_sorted(put.begin(), put.end(), byId)) std::sort(put.begin(), put.end(), byId);
    Builder b(dir_.size() + put.size() / kMaxChunk + 2);
    auto p = put.begin();
    const std::span<const Chunk> cs = chunks();
    for (size_t k = 0; k < cs.size(); ++k) {
      const std::span<const T> s = cs[k].span();
      // What falls into this chunk: up to its last id (beyond everything: the last chunk, unless it is full).
      const bool tail = k + 1 == cs.size() && cs[k].count < kMaxChunk;
      const auto stop = tail ? put.end() : std::partition_point(p, put.end(), [&](const T& x) { return !(s.back().id < x.id); });
      if (p == stop) {
        b.share(cs[k]);
        continue;
      }
      for (const T& x : s) {
        while (p != stop && p->id < x.id) b.run.push_back(std::move(*p++));
        if (p != stop && !(x.id < p->id)) b.run.push_back(std::move(*p++));
        else b.run.push_back(x);
      }
      b.run.insert(b.run.end(), std::make_move_iterator(p), std::make_move_iterator(stop));
      p = stop;
    }
    b.run.insert(b.run.end(), std::make_move_iterator(p), std::make_move_iterator(put.end()));  // (after a full last chunk)
    return b.take();
  }
  ChunkList with(T one) const {
    std::vector<T> put;
    put.push_back(std::move(one));
    return with(std::move(put));
  }

  // The list without the elements `gone` says yes to (asked once per element, in order). Shares every chunk that loses
  // none; the same chunks when nothing goes.
  template <class Gone>
  ChunkList without(Gone&& gone) const {
    Builder b(dir_.size() + 1);
    for (const Chunk& c : chunks()) {
      uint32_t out = 0;  // the elements of this chunk that go, a bit each
      for (uint32_t i = 0; i < c.count; ++i) out |= gone(std::as_const(c.items[i])) ? 1u << i : 0u;
      if (out == 0) {
        b.share(c);
        continue;
      }
      for (uint32_t i = 0; i < c.count; ++i)
        if ((out >> i & 1u) == 0) b.run.push_back(c.items[i]);
    }
    return b.take();
  }

  // Whether both have the same number of elements and `same(x, y)` holds for each pair; a chunk both share at the same
  // place is not compared.
  template <class Same>
  static bool equal(const ChunkList& a, const ChunkList& b, Same&& same) {
    if (a.size() != b.size()) return false;
    const_iterator x = a.begin(), y = b.begin();
    while (x != a.end()) {
      if (x.at_ == y.at_ && x.stop_ == y.stop_) {  // (the rest of one chunk)
        x.enter(x.chunk_ + 1), y.enter(y.chunk_ + 1);
        continue;
      }
      if (!same(*x, *y)) return false;
      ++x, ++y;
    }
    return true;
  }
  // f(x, y) for every id whose element is not the same in both lists (null: the list has none), in the order of the ids; a chunk both
  // share is stepped over. OPT H3: what an edit of a few of 78,000 cables touched, without reading the others.
  template <class F>
  static void changes(const ChunkList& a, const ChunkList& b, F&& f) {
    const_iterator x = a.begin(), y = b.begin();
    while (x.at_ != nullptr || y.at_ != nullptr) {
      if (x.at_ == y.at_) {  // (the rest of one chunk)
        x.enter(x.chunk_ + 1), y.enter(y.chunk_ + 1);
      } else if (y.at_ == nullptr || (x.at_ != nullptr && x->id < y->id)) {
        f(x.at_, static_cast<const T*>(nullptr));
        ++x;
      } else if (x.at_ == nullptr || y->id < x->id) {
        f(static_cast<const T*>(nullptr), y.at_);
        ++y;
      } else {
        if (!(*x == *y)) f(x.at_, y.at_);
        ++x, ++y;
      }
    }
  }
  friend bool operator==(const ChunkList& a, const ChunkList& b) {
    return equal(a, b, [](const T& x, const T& y) { return x == y; });
  }

private:
  static_assert(kMaxChunk <= 32, "without() keeps a bit per element of a chunk");

  // Makes a list front to back: chunks shared as they are, and `run`, the elements copied since the last of them.
  struct Builder {
    explicit Builder(size_t chunks) { dir.reserve(chunks); }
    std::vector<Chunk> dir;
    std::vector<T> run;

    static bool join(size_t a, size_t b) noexcept { return (a < kMinChunk || b < kMinChunk) && a + b <= kMaxChunk; }
    void share(const Chunk& c) {
      if (!run.empty()) {
        if (join(run.size(), c.count)) {
          run.insert(run.end(), c.items.get(), c.items.get() + c.count);
          return;
        }
        flush(false);
      }
      if (!dir.empty() && join(dir.back().count, c.count)) {  // (what lay between them is gone)
        reopen();
        run.insert(run.end(), c.items.get(), c.items.get() + c.count);
        return;
      }
      dir.push_back(c);
    }
    // The last chunk's elements back into the (empty or following) run.
    void reopen() {
      const Chunk c = std::move(dir.back());
      dir.pop_back();
      run.insert(run.begin(), c.items.get(), c.items.get() + c.count);
    }
    // The run as chunks: full ones at the list's end (new wires have the highest ids: they fill up), else even ones.
    void flush(bool end) {
      if (!dir.empty() && !run.empty() && join(dir.back().count, run.size())) reopen();
      size_t left = run.size(), pieces = (left + kMaxChunk - 1) / kMaxChunk, at = 0;
      for (; pieces > 0; --pieces) {
        const size_t n = end ? std::min<size_t>(left, kMaxChunk) : (left + pieces - 1) / pieces;
        std::shared_ptr<T[]> made = std::make_shared<T[]>(n);
        std::move(run.begin() + static_cast<std::ptrdiff_t>(at), run.begin() + static_cast<std::ptrdiff_t>(at + n), made.get());
        dir.push_back(Chunk{std::move(made), 0, static_cast<uint32_t>(n)});
        at += n, left -= n;
      }
      run.clear();
    }
    ChunkList take() {
      flush(true);
      ChunkList l;
      if (dir.empty()) return l;
      uint32_t first = 0;
      for (Chunk& c : dir) c.first = first, first += c.count;
      dir.push_back(Chunk{nullptr, first, 0});  // the end
      if (dir.capacity() > dir.size() + 4) dir.shrink_to_fit();
      l.dir_ = std::move(dir);
      return l;
    }
  };

  std::vector<Chunk> dir_;  // the chunks, then an empty one whose `first` is the size; empty: no elements
};

}  // namespace pq::doc
