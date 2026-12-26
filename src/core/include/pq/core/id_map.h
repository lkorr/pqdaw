// SS.8b: tables by a 32-bit id (a device, a track, a cable) for work off the audio thread that makes many of them and drops them soon
// after: a view's or the lowering's walk over a whole song. As std::unordered_map / _set for what they are used for there (find, count,
// at, [], emplace, try_emplace, iterating), but flat: the entries in one array, in the order they came, and one table of places beside it
// (open addressing, at most half full). No allocation per entry, no list to take apart. Any id is a key, 0 and ~0 too.
// Two things differ from the std ones: an entry MOVES when another is added (hold no reference or iterator over an insertion; reserve()
// keeps them for that many), and nothing is erased but all of it (clear).
#pragma once

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <stdexcept>
#include <tuple>
#include <utility>
#include <vector>

namespace pq {

namespace id_map_detail {
inline constexpr uint32_t kFree = ~uint32_t{0};  // (a place's `at`: no entry; entries are fewer)

// The places of the entries, by key. `keyAt(i)` is entry i's key (asked while growing).
class Places {
public:
  uint32_t find(uint32_t key) const noexcept {
    if (slots_.empty()) return kFree;
    for (size_t s = home(key);; s = (s + 1) & mask_) {
      const Slot& x = slots_[s];
      if (x.at == kFree || x.key == key) return x.at;
    }
  }
  // `key` is not there yet: its entry is the `at`-th.
  template <class KeyAt>
  void add(uint32_t key, uint32_t at, KeyAt&& keyAt) {
    if (2 * (size_t{at} + 1) > slots_.size()) grow(size_t{at} + 1, at, keyAt);
    put(key, at);
  }
  template <class KeyAt>
  void reserve(size_t entries, size_t held, KeyAt&& keyAt) {
    if (2 * entries > slots_.size()) grow(entries, held, keyAt);
  }
  void clear() noexcept { std::fill(slots_.begin(), slots_.end(), Slot{}); }

private:
  struct Slot {
    uint32_t key = 0;
    uint32_t at = kFree;
  };
  // Ids come in runs: multiplied by 2^32 / phi and the top bits taken, a run spreads evenly.
  size_t home(uint32_t key) const noexcept { return (key * 0x9E3779B1u) >> shift_; }
  void put(uint32_t key, uint32_t at) noexcept {
    size_t s = home(key);
    while (slots_[s].at != kFree) s = (s + 1) & mask_;
    slots_[s] = {key, at};
  }
  template <class KeyAt>
  void grow(size_t entries, size_t held, KeyAt&& keyAt) {
    const size_t n = std::bit_ceil(std::max<size_t>(16, 2 * entries));
    slots_.assign(n, Slot{});
    mask_ = n - 1;
    shift_ = 32 - static_cast<uint32_t>(std::countr_zero(n));
    for (size_t i = 0; i < held; ++i) put(keyAt(i), static_cast<uint32_t>(i));
  }
  std::vector<Slot> slots_;  // a power of two, or none
  size_t mask_ = 0;
  uint32_t shift_ = 32;
};
}  // namespace id_map_detail

template <class T>
class IdMap {
public:
  using value_type = std::pair<uint32_t, T>;
  using iterator = typename std::vector<value_type>::iterator;
  using const_iterator = typename std::vector<value_type>::const_iterator;

  iterator begin() noexcept { return list_.begin(); }
  iterator end() noexcept { return list_.end(); }
  const_iterator begin() const noexcept { return list_.begin(); }
  const_iterator end() const noexcept { return list_.end(); }
  size_t size() const noexcept { return list_.size(); }
  bool empty() const noexcept { return list_.empty(); }

  iterator find(uint32_t key) noexcept { return at_(list_, places_.find(key)); }
  const_iterator find(uint32_t key) const noexcept { return at_(list_, places_.find(key)); }
  size_t count(uint32_t key) const noexcept { return places_.find(key) != id_map_detail::kFree ? 1 : 0; }
  bool contains(uint32_t key) const noexcept { return count(key) != 0; }
  T& at(uint32_t key) { return const_cast<T&>(std::as_const(*this).at(key)); }
  const T& at(uint32_t key) const {
    const uint32_t i = places_.find(key);
    if (i == id_map_detail::kFree) throw std::out_of_range("IdMap::at");
    return list_[i].second;
  }

  template <class... A>
  std::pair<iterator, bool> try_emplace(uint32_t key, A&&... a) {
    if (const uint32_t i = places_.find(key); i != id_map_detail::kFree) return {list_.begin() + i, false};
    list_.emplace_back(std::piecewise_construct, std::forward_as_tuple(key), std::forward_as_tuple(std::forward<A>(a)...));
    places_.add(key, static_cast<uint32_t>(list_.size() - 1), [this](size_t i) { return list_[i].first; });
    return {list_.end() - 1, true};
  }
  template <class V>
  std::pair<iterator, bool> emplace(uint32_t key, V&& v) {
    return try_emplace(key, std::forward<V>(v));
  }
  T& operator[](uint32_t key) { return try_emplace(key).first->second; }

  void reserve(size_t n) {
    list_.reserve(n);
    places_.reserve(n, list_.size(), [this](size_t i) { return list_[i].first; });
  }
  void clear() noexcept {
    list_.clear();
    places_.clear();
  }

private:
  template <class L>
  static auto at_(L& list, uint32_t i) noexcept {
    return i == id_map_detail::kFree ? list.end() : list.begin() + i;
  }
  std::vector<value_type> list_;
  id_map_detail::Places places_;
};

class IdSet {
public:
  using const_iterator = std::vector<uint32_t>::const_iterator;
  IdSet() = default;
  IdSet(std::initializer_list<uint32_t> ids) {
    for (const uint32_t id : ids) insert(id);
  }
  const_iterator begin() const noexcept { return list_.begin(); }
  const_iterator end() const noexcept { return list_.end(); }
  size_t size() const noexcept { return list_.size(); }
  bool empty() const noexcept { return list_.empty(); }
  size_t count(uint32_t id) const noexcept { return places_.find(id) != id_map_detail::kFree ? 1 : 0; }
  bool contains(uint32_t id) const noexcept { return count(id) != 0; }
  std::pair<const_iterator, bool> insert(uint32_t id) {
    if (const uint32_t i = places_.find(id); i != id_map_detail::kFree) return {list_.begin() + i, false};
    list_.push_back(id);
    places_.add(id, static_cast<uint32_t>(list_.size() - 1), [this](size_t i) { return list_[i]; });
    return {list_.end() - 1, true};
  }
  void reserve(size_t n) {
    list_.reserve(n);
    places_.reserve(n, list_.size(), [this](size_t i) { return list_[i]; });
  }
  void clear() noexcept {
    list_.clear();
    places_.clear();
  }

private:
  std::vector<uint32_t> list_;
  id_map_detail::Places places_;
};

}  // namespace pq
