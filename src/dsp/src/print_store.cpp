// The print (pq/dsp/print_store.h).

#include "pq/dsp/print_store.h"

#include <immintrin.h>

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstring>
#include <new>

#include "pq/core/fast_math.h"

namespace pq::dsp {

// ---- The clock -----------------------------------------------------------------------------------------------------------

void PrintClock::push(double at, double frames, double tick, double ticksPerFrame, bool playing) noexcept {
  if (!(frames > 0.0)) return;
  const double rate = playing && ticksPerFrame > 0.0 ? ticksPerFrame : 0.0;
  if (count_ > 0) {
    Segment& s = ring_[(first_ + count_ - 1) % kSegments];
    // It runs on: the same speed, and the position within a tick of where the segment puts it (positions may be rounded).
    const bool same = at == s.end && (rate == 0.0 ? s.rate == 0.0
                                                  : std::fabs(rate - s.rate) <= 1e-9 * rate &&
                                                        std::fabs(tick - (s.tick + (at - s.at) * s.rate)) <= 1.0);
    if (same) {
      s.end = at + frames;
      return;
    }
  }
  if (count_ == kSegments) {
    first_ = (first_ + 1) % kSegments;
    --count_;
  }
  ring_[(first_ + count_) % kSegments] = Segment{at, at + frames, tick, rate};
  ++count_;
}

// ---- Bytes ---------------------------------------------------------------------------------------------------------------

namespace {

constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks);
constexpr double kJoin = kColumn / 16.0;  // spans this close to each other run on (rounded positions)

// The powers of eight level bytes: a product of three tables (bits 0–2, 3–5, 6–7), 0 for byte 0. (Not a gather: slow on
// CPUs with the 2023 microcode.)
struct Decoder {
  __m256 lo, mid, hi;
  __m256 operator()(const uint8_t* p) const noexcept {
    const __m256i v = _mm256_cvtepu8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p)));
    const __m256 a = _mm256_permutevar8x32_ps(lo, v), b = _mm256_permutevar8x32_ps(mid, _mm256_srli_epi32(v, 3));
    const __m256 c = _mm256_permutevar8x32_ps(hi, _mm256_srli_epi32(v, 6));
    const __m256 some = _mm256_castsi256_ps(_mm256_cmpgt_epi32(v, _mm256_setzero_si256()));
    return _mm256_and_ps(_mm256_mul_ps(_mm256_mul_ps(a, b), c), some);
  }
};

float sumOf(__m256 v) noexcept {
  __m128 s = _mm_add_ps(_mm256_castps256_ps128(v), _mm256_extractf128_ps(v, 1));
  s = _mm_add_ps(s, _mm_movehl_ps(s, s));
  return _mm_cvtss_f32(_mm_add_ss(s, _mm_shuffle_ps(s, s, 1)));
}

__m256i pack(__m256i a, __m256i b, __m256i c, __m256i d, bool sgn) noexcept {
  const __m256i x = _mm256_packs_epi32(a, b), y = _mm256_packs_epi32(c, d);
  const __m256i v = sgn ? _mm256_packs_epi16(x, y) : _mm256_packus_epi16(x, y);
  return _mm256_permutevar8x32_epi32(v, _mm256_setr_epi32(0, 4, 1, 5, 2, 6, 3, 7));
}

}  // namespace

void PrintStore::encode(const float* power, const float* side, const float* width, uint8_t* level, int8_t* pan,
                        uint8_t* w) const noexcept {
  const __m256 zero = _mm256_setzero_ps(), full = _mm256_set1_ps(255.0f), side1 = _mm256_set1_ps(127.0f);
  const __m256 perOct = _mm256_set1_ps(3.01029996f / kDbStep), base = _mm256_set1_ps(1.0f - kDbFloor / kDbStep);
  const __m256 tiny = _mm256_set1_ps(1e-30f);
  for (uint32_t r = 0; r < kRows; r += 32) {
    __m256i a[4], b[4];
    for (uint32_t j = 0; j < 4; ++j) {
      const __m256 p = _mm256_max_ps(_mm256_load_ps(power + r + 8 * j), tiny);
      const __m256 v = _mm256_min_ps(_mm256_max_ps(_mm256_fmadd_ps(fastLog2(p), perOct, base), zero), full);
      a[j] = _mm256_cvtps_epi32(v);
      const __m256 s = _mm256_div_ps(_mm256_mul_ps(_mm256_load_ps(side + r + 8 * j), side1), p);
      const __m256i some = _mm256_cmpgt_epi32(a[j], _mm256_setzero_si256());
      b[j] = _mm256_and_si256(_mm256_cvtps_epi32(_mm256_min_ps(_mm256_max_ps(s, _mm256_sub_ps(zero, side1)), side1)), some);
    }
    _mm256_store_si256(reinterpret_cast<__m256i*>(level + r), pack(a[0], a[1], a[2], a[3], false));
    _mm256_store_si256(reinterpret_cast<__m256i*>(pan + r), pack(b[0], b[1], b[2], b[3], true));
  }
  for (uint32_t c = 0; c < kWidthCells; c += 32) {
    __m256i a[4];
    for (uint32_t j = 0; j < 4; ++j)
      a[j] = _mm256_cvtps_epi32(_mm256_min_ps(_mm256_mul_ps(_mm256_load_ps(width + c + 8 * j), _mm256_set1_ps(127.5f)), full));
    _mm256_store_si256(reinterpret_cast<__m256i*>(w + c), pack(a[0], a[1], a[2], a[3], false));
  }
}

// ---- Set-up --------------------------------------------------------------------------------------------------------------

PrintStore::PrintStore(const Config& config) : cfg_(config), sources_(std::max(1u, config.maxSources)) {
  auto power = [](double steps) { return std::pow(10.0, steps * kDbStep / 10.0); };
  const double base = std::pow(10.0, (kDbFloor - kDbStep) / 10.0);
  for (uint32_t v = 1; v < 256; ++v) power_[v] = static_cast<float>(base * power(v));
  for (uint32_t i = 0; i < 8; ++i) {
    lo_[i] = static_cast<float>(base * power(i));
    mid_[i] = static_cast<float>(power(8.0 * i));
    hi_[i] = static_cast<float>(power(64.0 * (i & 3u)));
  }
  reader_ = *gate_.registerReader();
  gate_.goOffline(reader_);
}

PrintStore::~PrintStore() {
  for (uint32_t i = 0; i < sources_.size(); ++i) clear(i);
}

template <class T>
void PrintStore::retire(T* p, size_t bytes) {
  if (p == nullptr) return;
  bytes_.fetch_sub(bytes, std::memory_order_relaxed);
  gate_.retire(p);
}

void PrintStore::clear(uint32_t i) {
  if (i >= sources_.size()) return;
  Source* s = sources_[i].exchange(nullptr, std::memory_order_seq_cst);
  if (s == nullptr) return;
  for (std::atomic<Page*>& pp : s->pages) {
    Page* page = pp.load(std::memory_order_relaxed);
    if (page == nullptr) continue;
    for (std::atomic<Chunk*>& cp : page->chunks)
      if (Chunk* c = cp.load(std::memory_order_relaxed); c != nullptr) {
        retire(c->fine.load(std::memory_order_relaxed), sizeof(Fine));
        retire(c->mid.load(std::memory_order_relaxed), sizeof(Mid));
        retire(c->coarse.load(std::memory_order_relaxed), sizeof(Coarse));
        retire(c, sizeof(Chunk));
      }
    retire(page, sizeof(Page));
  }
  retire(s, sizeof(Source));
  stamp_.fetch_add(1, std::memory_order_release);
  gate_.collect();
}

// ---- The writer ----------------------------------------------------------------------------------------------------------

void PrintStore::write(uint32_t source, double tick0, double tick1, uint32_t revision, const SourceColumn& column, uint32_t keep) {
  if (source >= sources_.size() || !(tick1 > tick0) || !(tick1 > 0.0)) return;
  Source* s = sources_[source].load(std::memory_order_relaxed);
  if (s == nullptr) {
    s = new (std::nothrow) Source;
    if (s == nullptr) return;
    bytes_.fetch_add(sizeof(Source), std::memory_order_relaxed);
    sources_[source].store(s, std::memory_order_seq_cst);
  }
  Pen& p = s->pen;
  if ((p.column >= 0 || p.chunk >= 0) && std::fabs(tick0 - p.end) > kJoin) flush(source);
  p.end = tick1;
  revision = std::max(revision, 1u);
  for (double t = std::max(tick0, 0.0); t < tick1;) {
    // (+ 1e-6: a span that ends a rounding error short of a boundary does not open the column before it.)
    const auto c = static_cast<int64_t>(std::floor((t + 1e-6) / kColumn));
    const double top = static_cast<double>(c + 1) * kColumn, end = std::min(tick1, top);
    if (c != p.column) {
      commit(*s);
      p.column = c;
      p.covered = 0.0;
      p.revision = revision;
      p.keep = 0;
      p.sound = false;
    }
    const double heard = end - t;
    if (!column.silent) {
      if (!p.sound) {
        p.power.fill(0.0f);
        p.side.fill(0.0f);
        p.width.fill(0.0f);
        p.weight.fill(0.0f);
        p.sound = true;
      }
      const __m256 w = _mm256_set1_ps(static_cast<float>(heard));
      for (uint32_t r = 0; r < kRows; r += 8) {
        _mm256_store_ps(&p.power[r], _mm256_fmadd_ps(w, _mm256_load_ps(&column.power[r]), _mm256_load_ps(&p.power[r])));
        _mm256_store_ps(&p.side[r], _mm256_fmadd_ps(w, _mm256_load_ps(&column.side[r]), _mm256_load_ps(&p.side[r])));
      }
      for (uint32_t i = 0; i < kWidthCells; i += 4) {
        // A width counts by the power it is about.
        const float* q = &column.power[static_cast<size_t>(i) * SourceColumn::kWidthRows];
        __m128 a = _mm_load_ps(q), b = _mm_load_ps(q + 4), d = _mm_load_ps(q + 8), e = _mm_load_ps(q + 12);
        _MM_TRANSPOSE4_PS(a, b, d, e);
        const __m128 g = _mm_mul_ps(_mm256_castps256_ps128(w), _mm_add_ps(_mm_add_ps(a, b), _mm_add_ps(d, e)));
        _mm_store_ps(&p.weight[i], _mm_add_ps(_mm_load_ps(&p.weight[i]), g));
        _mm_store_ps(&p.width[i], _mm_fmadd_ps(g, _mm_load_ps(&column.width[i]), _mm_load_ps(&p.width[i])));
      }
    }
    p.covered += heard;
    p.revision = std::min(p.revision, revision);
    p.keep = std::max(p.keep, keep);
    t = end;
    if (end >= top - 1e-6) {
      commit(*s);
      t = std::max(t, top);
    }
  }
}

void PrintStore::follow(uint32_t i) noexcept {
  if (i >= sources_.size()) return;
  Source* s = sources_[i].load(std::memory_order_relaxed);
  if (s != nullptr) s->head.store(s->pen.column >= 0 ? s->pen.column : static_cast<int64_t>(std::floor((s->pen.end + 1e-6) / kColumn)), std::memory_order_release);
}

void PrintStore::flush(uint32_t source) {
  if (source >= sources_.size()) return;
  Source* s = sources_[source].load(std::memory_order_relaxed);
  if (s == nullptr) return;
  commit(*s);
  if (s->pen.chunk < 0) return;
  if (Chunk* c = s->chunk(s->pen.chunk); c != nullptr) settle(*c, ~0u);
  s->pen.chunk = -1;
}

void PrintStore::commit(Source& s) {
  Pen& p = s.pen;
  const int64_t column = p.column;
  p.column = -1;
  if (column < 0 || !(p.covered > 0.0)) return;
  const int64_t index = column >> kChunkShift;
  Chunk* c = chunkFor(s, index);
  if (c == nullptr) return;
  if (p.chunk != index && p.chunk >= 0)
    if (Chunk* before = s.chunk(p.chunk); before != nullptr) settle(*before, ~0u);
  p.chunk = index;
  const auto i = static_cast<uint32_t>(column & (kChunkColumns - 1));
  const uint32_t had = c->revisions[i].load(std::memory_order_relaxed);
  const bool kept = p.keep != 0 && had >= p.keep;
  if (!kept && (p.covered >= 0.5 * kColumn || had < p.revision)) store(*c, i, p);
  // The coarse columns this one completes.
  uint32_t done = 0;
  if ((i & 3u) == 3u) done |= 1u << (i >> 2);
  if ((i & 15u) == 15u) done |= 1u << (16 + (i >> 4));
  if (i == 63u) done |= 1u << 20;
  if (done != 0) settle(*c, done);
}

void PrintStore::store(Chunk& c, uint32_t i, Pen& p) {
  alignas(32) uint8_t level[kRows], width[kWidthCells];
  alignas(32) int8_t pan[kRows];
  bool any = false;
  if (p.sound) {
    const __m256 per = _mm256_set1_ps(static_cast<float>(1.0 / p.covered)), tiny = _mm256_set1_ps(1e-30f);
    for (uint32_t r = 0; r < kRows; r += 8) {
      _mm256_store_ps(&p.power[r], _mm256_mul_ps(_mm256_load_ps(&p.power[r]), per));
      _mm256_store_ps(&p.side[r], _mm256_mul_ps(_mm256_load_ps(&p.side[r]), per));
    }
    for (uint32_t w = 0; w < kWidthCells; w += 8)
      _mm256_store_ps(&p.width[w], _mm256_div_ps(_mm256_load_ps(&p.width[w]), _mm256_max_ps(_mm256_load_ps(&p.weight[w]), tiny)));
    encode(p.power.data(), p.side.data(), p.width.data(), level, pan, width);
    __m256i m = _mm256_setzero_si256();
    for (uint32_t r = 0; r < kRows; r += 32) m = _mm256_or_si256(m, _mm256_load_si256(reinterpret_cast<const __m256i*>(level + r)));
    any = _mm256_testz_si256(m, m) == 0;
  }
  const uint64_t bit = uint64_t{1} << i, sound = c.sound.load(std::memory_order_relaxed);
  if (any || (sound & bit) != 0) {
    if (!cellsFor(c)) return;
    // The coarse columns over it are behind from before its cells change until they are built.
    c.behind.store(c.behind.load(std::memory_order_relaxed) | 1u << (i >> 2) | 1u << (16 + (i >> 4)) | 1u << 20,
                   std::memory_order_release);
    Fine& f = *c.fine.load(std::memory_order_relaxed);
    uint8_t* l = &f.level[static_cast<size_t>(i) * kRows];
    int8_t* q = &f.pan[static_cast<size_t>(i) * kRows];
    uint8_t* w = &f.width[static_cast<size_t>(i) * kWidthCells];
    if (any) {
      std::memcpy(l, level, kRows);
      std::memcpy(q, pan, kRows);
      std::memcpy(w, width, kWidthCells);
    } else {
      std::memset(l, 0, kRows);
      std::memset(q, 0, kRows);
      std::memset(w, 0, kWidthCells);
    }
    c.sound.store(any ? sound | bit : sound & ~bit, std::memory_order_release);
    if (!any && (sound & ~bit) == 0) freeCells(c);
  } else {
    c.behind.store(c.behind.load(std::memory_order_relaxed) | 1u << (i >> 2) | 1u << (16 + (i >> 4)) | 1u << 20,
                   std::memory_order_release);  // (their revisions)
  }
  const uint32_t look = looks_.load(std::memory_order_relaxed);
  for (std::atomic<uint32_t>* seen : {&c.fineSeen, &c.midSeen, &c.coarseSeen}) seen->store(look, std::memory_order_relaxed);
  touch(c, i, p.revision);
}

void PrintStore::touch(Chunk& c, uint32_t node, uint32_t revision) noexcept {
  const uint32_t n = stamp_.load(std::memory_order_relaxed) + 1;
  c.revisions[node].store(revision, std::memory_order_relaxed);
  c.stamps[node].store(n, std::memory_order_release);
  c.stamp.store(n, std::memory_order_release);
  stamp_.store(n, std::memory_order_release);
}

void PrintStore::settle(Chunk& c, uint32_t mask) noexcept {
  uint32_t todo = c.behind.load(std::memory_order_relaxed) & mask;
  // Ascending: a level's columns before the next level's, which are made of them.
  for (; todo != 0; todo &= todo - 1) build(c, static_cast<uint32_t>(_tzcnt_u32(todo)));
}

void PrintStore::build(Chunk& c, uint32_t n) noexcept {
  const uint32_t level = n < 16 ? 1 : n < 20 ? 2 : 3, i = n - (kNodeAt[level] - kChunkColumns);
  const uint32_t from = kNodeAt[level - 1] + 4 * i;  // the node of its first part
  uint32_t revision = 0;
  for (uint32_t j = 0; j < 4; ++j) {
    const uint32_t r = c.revisions[from + j].load(std::memory_order_relaxed);
    if (r != 0) revision = revision == 0 ? r : std::min(revision, r);
  }
  // (Without its parts, because they were given up, it stays as it is: then none of them has changed.)
  if (const auto [l, p, w] = Parts(c).at(level - 1, 4 * i); l != nullptr) {
    alignas(32) float power[kRows], side[kRows], width[kWidthCells];
    alignas(32) float part[4][kRows];
    const Decoder decode{_mm256_load_ps(lo_.data()), _mm256_load_ps(mid_.data()), _mm256_load_ps(hi_.data())};
    const __m256 quarter = _mm256_set1_ps(0.25f), pan1 = _mm256_set1_ps(1.0f / 127.0f);
    for (uint32_t r = 0; r < kRows; r += 8) {
      __m256 sp = _mm256_setzero_ps(), ss = sp;
      for (uint32_t j = 0; j < 4; ++j) {
        const __m256 v = decode(l + j * kRows + r);
        _mm256_store_ps(part[j] + r, v);
        const __m256 q = _mm256_cvtepi32_ps(_mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p + j * kRows + r))));
        sp = _mm256_add_ps(sp, v);
        ss = _mm256_fmadd_ps(v, q, ss);
      }
      _mm256_store_ps(power + r, _mm256_mul_ps(sp, quarter));
      _mm256_store_ps(side + r, _mm256_mul_ps(ss, _mm256_mul_ps(quarter, pan1)));
    }
    for (uint32_t k = 0; k < kWidthCells; ++k) {
      float sum = 0.0f, weight = 1e-30f;
      for (uint32_t j = 0; j < 4; ++j) {
        const float* q = part[j] + static_cast<size_t>(k) * SourceColumn::kWidthRows;
        const float g = q[0] + q[1] + q[2] + q[3];
        weight += g;
        sum += g * static_cast<float>(w[j * kWidthCells + k]);
      }
      width[k] = sum / weight / 127.5f;
    }
    alignas(32) uint8_t le[kRows], we[kWidthCells];
    alignas(32) int8_t pe[kRows];
    encode(power, side, width, le, pe, we);
    const auto put = [&](auto& out, size_t to) {
      std::memcpy(&out.level[to * kRows], le, kRows);
      std::memcpy(&out.pan[to * kRows], pe, kRows);
      std::memcpy(&out.width[to * kWidthCells], we, kWidthCells);
    };
    if (level == 1) put(*c.mid.load(std::memory_order_relaxed), n);  // (there, as its parts are)
    else put(*c.coarse.load(std::memory_order_relaxed), size_t{kChunkColumns} + n - kNodeAt[2]);
  }
  touch(c, kChunkColumns + n, revision);
  c.behind.store(c.behind.load(std::memory_order_relaxed) & ~(1u << n), std::memory_order_release);
}

// ---- Memory --------------------------------------------------------------------------------------------------------------

PrintStore::Chunk* PrintStore::chunkFor(Source& s, int64_t index) {
  if (index < 0 || index >= int64_t{kPages} * kPageChunks) return nullptr;
  std::atomic<Page*>& pp = s.pages[static_cast<size_t>(index) / kPageChunks];
  Page* page = pp.load(std::memory_order_relaxed);
  if (page == nullptr) {
    page = new (std::nothrow) Page;
    if (page == nullptr) return nullptr;
    bytes_.fetch_add(sizeof(Page), std::memory_order_relaxed);
    pp.store(page, std::memory_order_seq_cst);
  }
  std::atomic<Chunk*>& cp = page->chunks[static_cast<size_t>(index) % kPageChunks];
  Chunk* c = cp.load(std::memory_order_relaxed);
  if (c == nullptr) {
    c = new (std::nothrow) Chunk;
    if (c == nullptr) return nullptr;
    bytes_.fetch_add(sizeof(Chunk), std::memory_order_relaxed);
    cp.store(c, std::memory_order_seq_cst);
  }
  return c;
}

bool PrintStore::cellsFor(Chunk& c) {
  if (c.fine.load(std::memory_order_relaxed) != nullptr) return true;
  Mid* mid = c.mid.load(std::memory_order_relaxed);
  Coarse* coarse = c.coarse.load(std::memory_order_relaxed);
  makeRoom(sizeof(Fine) + (mid == nullptr ? sizeof(Mid) : 0) + (coarse == nullptr ? sizeof(Coarse) : 0), &c);
  const uint64_t sound = c.sound.load(std::memory_order_relaxed);
  if (coarse == nullptr) {
    coarse = new (std::nothrow) Coarse();  // zeros
    if (coarse == nullptr) return false;
    bytes_.fetch_add(sizeof(Coarse), std::memory_order_relaxed);
    c.coarse.store(coarse, std::memory_order_seq_cst);
  }
  // A part that was given up: what is known of it is the level over it, a mean over all its columns. Only those that sounded get
  // cells, as much louder as they are fewer: the stretch keeps its energy (a hit in a bar of silence is one again, not a trace).
  const auto copy = [](auto& to, size_t i, const auto& from, size_t up, double louder) {
    const auto steps = static_cast<int>(std::lround(10.0 * std::log10(louder) / static_cast<double>(kDbStep)));
    const uint8_t* const was = &from.level[up * kRows];
    uint8_t* const is = &to.level[i * kRows];
    for (uint32_t r = 0; r < kRows; ++r) is[r] = was[r] == 0 ? uint8_t{0} : static_cast<uint8_t>(std::clamp(was[r] + steps, 1, 255));
    std::memcpy(&to.pan[i * kRows], &from.pan[up * kRows], kRows);
    std::memcpy(&to.width[i * kWidthCells], &from.width[up * kWidthCells], kWidthCells);
  };
  if (mid == nullptr) {
    mid = new (std::nothrow) Mid();
    if (mid == nullptr) return false;
    bytes_.fetch_add(sizeof(Mid), std::memory_order_relaxed);
    for (size_t i = 0; i < kNodeAt[2] - kNodeAt[1]; ++i)
      if (const int in = std::popcount(sound >> (4 * i) & 15u); in != 0) copy(*mid, i, *coarse, i / 4, 4.0 * in / std::popcount(sound >> (i / 4 * 16) & 0xFFFFu));
    c.mid.store(mid, std::memory_order_seq_cst);
  }
  Fine* const fine = new (std::nothrow) Fine();
  if (fine == nullptr) return false;
  bytes_.fetch_add(sizeof(Fine), std::memory_order_relaxed);
  for (uint64_t left = sound; left != 0; left &= left - 1) {
    const auto i = static_cast<size_t>(_tzcnt_u64(left));
    copy(*fine, i, *mid, i / 4, 4.0 / std::popcount(sound >> (i / 4 * 4) & 15u));
  }
  c.fine.store(fine, std::memory_order_seq_cst);
  return true;
}

template <class T>
void PrintStore::drop(Chunk& c, std::atomic<T*>& part) {
  settle(c, ~0u);
  retire(part.exchange(nullptr, std::memory_order_seq_cst), sizeof(T));
  const uint32_t n = stamp_.load(std::memory_order_relaxed) + 1;
  c.stamp.store(n, std::memory_order_release);
  stamp_.store(n, std::memory_order_release);
}

void PrintStore::freeCells(Chunk& c) {
  retire(c.fine.exchange(nullptr, std::memory_order_seq_cst), sizeof(Fine));
  retire(c.mid.exchange(nullptr, std::memory_order_seq_cst), sizeof(Mid));
  retire(c.coarse.exchange(nullptr, std::memory_order_seq_cst), sizeof(Coarse));
  gate_.collect();
}

void PrintStore::forget(Chunk& c) {
  c.sound.store(0, std::memory_order_release);
  c.behind.store(0, std::memory_order_release);
  freeCells(c);
  for (uint32_t i = 0; i < kChunkNodes; ++i)
    if (i >= kChunkColumns || c.revisions[i].load(std::memory_order_relaxed) != 0) touch(c, i, 0);  // (never printed: no stamp)
}

void PrintStore::makeRoom(size_t bytes, const Chunk* keep) {
  const auto over = [&](size_t limit) { return bytes_.load(std::memory_order_relaxed) + bytes > limit; };
  if (!over(cfg_.maxBytes)) {
    gate_.collect();
    return;
  }
  // A pass goes over all chunks (over ten thousand at the default limit, once most have only their coarse columns left), and
  // at the limit every chunk that gets cells needs room: so one makes some ahead, for the next few dozen.
  const size_t most = cfg_.maxBytes - cfg_.maxBytes / 64;
  struct Victim {
    uint64_t key;
    Chunk* chunk;
    uint32_t part;  // what goes: the finest it has (Parts::finest)
    bool operator<(const Victim& o) const noexcept { return key < o.key; }
  };
  std::array<Victim, 128> next;  // the first to go, as a heap: the last of them on top
  while (over(most)) {
    // In this order: fine columns nobody has looked at lately, then those of level 1, the same two of what is on screen; and only
    // when nobody has any of them left the chunks themselves, so that a song stays known as a whole: those nobody has looked
    // at, those on screen. The longest unseen (or unwritten) of a kind first. Never what is being written: it would be made again
    // at its source's next column, out of less, and with it another's given up, column after column.
    const uint32_t now = looks_.load(std::memory_order_relaxed);
    size_t n = 0;
    auto offer = [&](Chunk& c) {
      const uint32_t part = Parts(c).finest(), seen = (part == 0 ? c.fineSeen : part == 1 ? c.midSeen : c.coarseSeen).load(std::memory_order_relaxed);
      const bool lately = now - seen <= 2;
      const uint32_t kind = part == 2 ? (lately ? 5u : 4u) : part + (lately ? 2u : 0u);
      const Victim v{uint64_t{kind} << 61 | uint64_t{seen & 0x1FFFFFFFu} << 32 | c.stamp.load(std::memory_order_relaxed), &c, part};
      if (n == next.size()) {
        if (!(v < next[0])) return;
        std::pop_heap(next.begin(), next.end());
        --n;
      }
      next[n++] = v;
      std::push_heap(next.begin(), next.begin() + static_cast<ptrdiff_t>(n));
    };
    for (const std::atomic<Source*>& sp : sources_) {
      const Source* s = sp.load(std::memory_order_relaxed);
      if (s == nullptr) continue;
      const Chunk* const open = s->pen.chunk >= 0 ? s->chunk(s->pen.chunk) : nullptr;
      for (const std::atomic<Page*>& pp : s->pages) {
        Page* page = pp.load(std::memory_order_relaxed);
        if (page == nullptr) continue;
        for (std::atomic<Chunk*>& cp : page->chunks) {
          Chunk* c = cp.load(std::memory_order_relaxed);
          if (c != nullptr && c != keep && c != open && c->coarse.load(std::memory_order_relaxed) != nullptr) offer(*c);
        }
      }
    }
    if (n == 0) break;
    std::sort_heap(next.begin(), next.begin() + static_cast<ptrdiff_t>(n));
    for (size_t i = 0; i < n && over(most); ++i) {
      Chunk& c = *next[i].chunk;
      if (next[i].part == 0) drop(c, c.fine);
      else if (next[i].part == 1) drop(c, c.mid);
      else forget(c);
    }
  }
  gate_.collect();
}

// ---- The reader ----------------------------------------------------------------------------------------------------------

PrintStore::Block PrintStore::block(Chunk& c, int64_t index, uint32_t level) const noexcept {
  Block b;
  b.column = index << kChunkShift;
  b.stamp = c.stamp.load(std::memory_order_acquire);  // before the cells
  level = std::min(level, kLevels - 1);
  const Parts parts(c);
  if (parts.coarse != nullptr) level = std::max(level, parts.finest());
  const uint32_t look = looks_.load(std::memory_order_relaxed);
  if (level == 0) c.fineSeen.store(look, std::memory_order_relaxed);
  if (level <= 1) c.midSeen.store(look, std::memory_order_relaxed);
  c.coarseSeen.store(look, std::memory_order_relaxed);
  b.level = level;
  b.columns = kChunkColumns >> (2 * level);
  b.stamps = &c.stamps[kNodeAt[level]];
  b.revisions = &c.revisions[kNodeAt[level]];
  const Node n = parts.at(level, 0);
  b.levels = n.level;
  b.pans = n.pan;
  b.widths = n.width;
  b.cells = b.levels != nullptr;
  return b;
}

uint32_t PrintStore::View::revision(uint32_t source, int64_t column) const noexcept {
  const Source* s = store_->source(source);
  if (s == nullptr || column < 0 || column >= int64_t{kPages} * kPageChunks * kChunkColumns) return 0;
  const Chunk* c = s->chunk(column >> kChunkShift);
  return c != nullptr ? c->revisions[static_cast<size_t>(column & (kChunkColumns - 1))].load(std::memory_order_acquire) : 0;
}

bool PrintStore::View::gaveUp(uint32_t source, int64_t column) const noexcept {
  const Source* s = store_->source(source);
  if (s == nullptr || column < 0 || column >= int64_t{kPages} * kPageChunks * kChunkColumns) return false;
  const Chunk* c = s->chunk(column >> kChunkShift);
  if (c == nullptr) return false;
  const auto i = static_cast<size_t>(column & (kChunkColumns - 1));
  const uint32_t stamp = c->stamps[i].load(std::memory_order_acquire);  // before the revision: a first print stores that one first
  return stamp != 0 && c->revisions[i].load(std::memory_order_acquire) == 0;
}

bool PrintStore::View::printed(uint32_t source, Ticks from, Ticks to, uint32_t revision) const noexcept {
  for (int64_t c = std::max<Ticks>(from, 0) / kColumnTicks; c * kColumnTicks < to; ++c)
    if (const uint32_t r = this->revision(source, c); r == 0 || r < revision) return false;
  return true;
}

double PrintStore::rows(const uint8_t* level, const int8_t* pan, const Query& q) const noexcept {
  const float* w = q.weight;
  auto cell = [&](uint32_t r) noexcept {
    return !q.panned || (pan[r] >= q.panLo && pan[r] <= q.panHi) ? static_cast<double>(power_[level[r]] * w[r]) : 0.0;
  };
  const auto first = static_cast<uint32_t>(q.r0);
  const auto last = std::min(static_cast<uint32_t>(q.r1), kRows);
  if (first == last) return cell(first) * static_cast<double>(q.r1 - q.r0);
  double sum = cell(first) * (1.0 - static_cast<double>(q.r0 - static_cast<float>(first)));
  if (last < kRows && q.r1 > static_cast<float>(last)) sum += cell(last) * static_cast<double>(q.r1 - static_cast<float>(last));
  uint32_t r = first + 1;
  const Decoder decode{_mm256_load_ps(lo_.data()), _mm256_load_ps(mid_.data()), _mm256_load_ps(hi_.data())};
  __m256 a = _mm256_setzero_ps(), b = a;
  if (!q.panned) {
    for (; r + 16 <= last; r += 16) {
      a = _mm256_fmadd_ps(decode(level + r), _mm256_loadu_ps(w + r), a);
      b = _mm256_fmadd_ps(decode(level + r + 8), _mm256_loadu_ps(w + r + 8), b);
    }
  } else {
    const __m256i lo = _mm256_set1_epi32(q.panLo - 1), hi = _mm256_set1_epi32(q.panHi + 1);
    auto in = [&](const int8_t* p) noexcept {
      const __m256i v = _mm256_cvtepi8_epi32(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(p)));
      return _mm256_castsi256_ps(_mm256_and_si256(_mm256_cmpgt_epi32(v, lo), _mm256_cmpgt_epi32(hi, v)));
    };
    for (; r + 16 <= last; r += 16) {
      a = _mm256_fmadd_ps(_mm256_and_ps(decode(level + r), in(pan + r)), _mm256_loadu_ps(w + r), a);
      b = _mm256_fmadd_ps(_mm256_and_ps(decode(level + r + 8), in(pan + r + 8)), _mm256_loadu_ps(w + r + 8), b);
    }
  }
  sum += static_cast<double>(sumOf(_mm256_add_ps(a, b)));
  for (; r < last; ++r) sum += cell(r);
  return sum;
}

double PrintStore::sum(const Chunk& c, const Parts& parts, uint32_t level, uint32_t i, double a, double b, const Query& q) const noexcept {
  const double n = span(level), x0 = i * n, x1 = x0 + n;
  const double over = std::min(b, x1) - std::max(a, x0);
  if (!(over > 0.0)) return 0.0;
  const uint32_t s = span(level);
  const uint64_t under = (s == 64 ? ~uint64_t{0} : (uint64_t{1} << s) - 1) << (i * s);
  if ((c.sound.load(std::memory_order_acquire) & under) == 0) return 0.0;
  const Node here = parts.at(level, i);
  const auto all = [&] { return over * rows(here.level, here.pan, q); };
  if (level <= parts.finest()) return all();
  // A pan range looks at the pans of 4 columns at the coarsest: over longer stretches notes to the left and right of it
  // would average into it.
  const bool usable = here.level != nullptr && (level == 1 || !q.panned) && ((c.behind.load(std::memory_order_acquire) >> (kNodeAt[level] - kChunkColumns + i)) & 1u) == 0;
  if (usable && over >= n) return all();
  double t = 0.0;
  for (uint32_t j = 0; j < 4; ++j) t += sum(c, parts, level - 1, 4 * i + j, a, b, q);
  return t;
}

double PrintStore::View::energy(uint32_t source, std::span<const Region> regions, const float* weight) const noexcept {
  static constexpr std::array<float, kRows> kEven = [] {
    std::array<float, kRows> v{};
    v.fill(1.0f);
    return v;
  }();
  const Source* s = store_->source(source);
  if (s == nullptr) return 0.0;
  double total = 0.0;
  for (const Region& g : regions) {
    Query q;
    q.weight = weight != nullptr ? weight : kEven.data();
    q.r0 = std::clamp(sourceRowOf(std::max(g.fLo, 1.0f)), 0.0f, static_cast<float>(kRows));
    q.r1 = std::clamp(sourceRowOf(std::max(g.fHi, 1.0f)), 0.0f, static_cast<float>(kRows));
    if (!(q.r1 > q.r0) || g.to <= g.from) continue;
    q.panLo = static_cast<int32_t>(std::ceil(std::clamp(g.panLo, -1.0f, 1.0f) * 127.0f - 1e-3f));
    q.panHi = static_cast<int32_t>(std::floor(std::clamp(g.panHi, -1.0f, 1.0f) * 127.0f + 1e-3f));
    q.panned = q.panLo > -127 || q.panHi < 127;
    const double a = std::max(0.0, static_cast<double>(g.from) / kColumn), b = static_cast<double>(g.to) / kColumn;
    const int64_t end = std::min<int64_t>(static_cast<int64_t>(std::ceil(b / kChunkColumns)), int64_t{kPages} * kPageChunks);
    for (auto i = static_cast<int64_t>(a) >> kChunkShift; i < end; ++i) {
      const Chunk* c = s->chunk(i);
      if (c == nullptr) continue;
      const Parts parts(*c);
      if (parts.coarse == nullptr) continue;
      const double x = static_cast<double>(i * kChunkColumns);
      total += store_->sum(*c, parts, kLevels - 1, 0, a - x, b - x, q);
    }
  }
  return total * kColumn;
}

}  // namespace pq::dsp
