// SS.2: which pictures of songs are read, kept and drawn anew: song_pictures.h.

#include "pq/views/song_pictures.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <set>
#include <utility>

#include "pq/ui/renderer.h"

namespace pq::views {

using library::SongItem;
using library::SongKind;

namespace {

// A cell: the copy, under it its half, that one's half, and that one's. A clear pixel round each.
constexpr uint32_t kHalves = 3, kCellW = SongPictures::kCell + 2, kCellH = SongPictures::kCell + 2 + SongPictures::kCell / 2 + 2;
constexpr uint32_t kPerRow = 8, kRows = 5, kPerPage = kPerRow * kRows, kPageW = kCellW * kPerRow, kPageH = kCellH * kRows;
constexpr uint64_t kPageBytes = uint64_t{4} * kPageW * kPageH;
static_assert(SongPictures::kPages * kPageBytes < SongPictures::kBytes);
// Where in its cell the copy (0) or a half of it is.
constexpr std::pair<uint32_t, uint32_t> placeOf(uint32_t half) noexcept {
  uint32_t x = 1;
  for (uint32_t i = 1; i < half; ++i) x += (SongPictures::kCell >> i) + 2;
  return {x, half == 0 ? 1 : SongPictures::kCell + 3};
}
constexpr double kComing = 0.2;     // seconds
constexpr float kEnough = 0.8f;     // of the px on the screen: a level that has as many is as good
constexpr size_t kAtOnce = 3;       // levels being read

double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
SongStamp stampOf(const SongItem& it) { return {it.key.size, it.changed}; }

}  // namespace

SongPictures::SongPictures(std::filesystem::path dir, Poster post, std::function<void()> changed)
    : dir_(std::move(dir)), post_(std::move(post)), changed_(std::move(changed)), lookText_(look_.text()) {}

SongPictures::~SongPictures() {
  *alive_ = false;
  if (thread_.joinable()) {
    {
      const std::lock_guard lock(mutex_);
      stop_ = true;
      jobs_.clear();
    }
    wake_.notify_one();
    thread_.join();
  }
  for (auto& [item, e] : entries_) dropAll(e);
  if (pool_)
    for (const ui::TextureId t : pages_) pool_->destroy(t);
}

std::filesystem::path SongPictures::fileOf(const SongItem& it) const {
  char name[64];
  if (it.key.hasFileId()) {
    size_t n = static_cast<size_t>(std::snprintf(name, sizeof name, "%016llx-", static_cast<unsigned long long>(it.key.volume)));
    for (const auto b : it.key.fileId)
      if (n + 3 < sizeof name) n += static_cast<size_t>(std::snprintf(name + n, sizeof name - n, "%02x", static_cast<unsigned>(b)));
  } else {
    uint64_t h = 14695981039346656037ull;
    for (const char c : it.key.path) h = (h ^ static_cast<uint8_t>(c)) * 1099511628211ull;
    std::snprintf(name, sizeof name, "p%016llx", static_cast<unsigned long long>(h));
  }
  return dir_ / (std::string(name) + ".pqi");
}

const SongPictureHead* SongPictures::head(uint32_t item) const {
  const auto e = entries_.find(item);
  return e != entries_.end() ? e->second.head.get() : nullptr;
}

// The largest of its levels that goes into a cell.
size_t SongPictures::smallOf(const SongPictureHead& h) noexcept {
  for (size_t i = 0; i < std::min(h.levels.size(), kLevels); ++i)
    if (std::max(h.levels[i].w, h.levels[i].h) <= kCell) return i;
  return std::min(h.levels.size(), kLevels) - 1;  // (as large as it is: not in a cell then)
}

size_t SongPictures::levelFor(const SongPictureHead& h, float px) noexcept {
  size_t i = std::min(h.levels.size(), kLevels) - 1;
  while (i > 0 && static_cast<float>(h.levels[i].w) < kEnough * px) --i;
  return i;
}

// ---- what is to be read and drawn -----------------------------------------------------------------------------------

void SongPictures::look(const library::SongMap& map, std::span<const Seen> seen, const SongLook& look, const Canvas& canvas) {
  ++frame_;
  coming_ = false, frameBytes_ = 0;
  if (dir_.empty()) return;
  if (look_.theme != look.theme || !(look_.parts == look.parts) || look_.order != look.order) look_ = look, lookText_ = look.text();
  struct File {
    uint32_t item;
    std::filesystem::path file;
    float px;
  };
  std::vector<File> files;
  std::vector<std::pair<float, uint32_t>> want;
  if (canvas.w == 0 || canvas.h == 0) return;
  const double shape = std::log(static_cast<double>(canvas.w) / canvas.h);
  const long steps = std::lround(shape / std::log(kShape));
  const auto isNow = [&](const std::optional<Of>& of, const SongItem& it) { return of && of->of == stampOf(it) && of->shape == steps && of->look == lookText_; };
  bool more = false;  // one is wanted that the maker was not told of as it is wanted now
  // One that had no room is read again when there is some: counted when the first asks.
  std::optional<Room> left;
  const auto retry = [&](Entry& e, size_t level) {
    if (e.levels[level].state != Level::State::NoRoom) return;
    if (!left) left = room();
    const uint32_t w = e.head->levels[level].w, h = e.head->levels[level].h;
    if (std::max(w, h) <= kCell) {
      if (left->cells == 0) return;
      --left->cells;
    } else {
      const uint64_t bytes = uint64_t{4} * w * h;
      if (left->own == 0 || (own_ > 0 && bytes > left->bytes)) return;
      --left->own, left->bytes -= std::min(left->bytes, bytes);
    }
    e.levels[level].state = Level::State::No;
  };
  for (const Seen& s : seen) {
    if (s.item >= map.items().size() || map[s.item].kind == SongKind::Folder || !map[s.item].here) continue;
    const SongItem& it = map[s.item];
    Entry& e = entries_[s.item];
    if (e.file.empty()) e.file = fileOf(it);
    if (!e.known) {
      if (!std::exchange(e.asking, true)) files.push_back({s.item, e.file, s.px});
      continue;
    }
    if (e.head) {
      const size_t small = smallOf(*e.head), best = std::min(levelFor(*e.head, s.px), small);
      retry(e, small);
      if (best != small) retry(e, best);
      if (e.levels[small].state == Level::State::No) ask(s.item, e, small);
      else if (e.levels[best].state == Level::State::No && loading_ < kAtOnce) ask(s.item, e, best);
    }
    const bool old = !e.head || !(e.head->of == stampOf(it)) || e.head->look != lookText_ || std::fabs(shape - std::log(std::max(e.head->canvas, 0.01f))) > std::log(kShape);
    if (!old || s.px < kWorth * canvas.unit || isNow(e.made, it)) continue;
    want.push_back({s.px, s.item});
    more = more || !isNow(e.wants, it);
  }
  // With the head those levels that are to be seen at once: a picture that is replaced changes from one frame to the next.
  for (File& f : files)
    run([this, f = std::move(f)] {
      std::shared_ptr<const SongPictureHead> head;
      auto levels = std::make_shared<std::vector<std::pair<size_t, ui::Image>>>();
      if (Result<SongPictureHead> h = readSongPictureHead(f.file); h) {
        head = std::make_shared<const SongPictureHead>(std::move(*h));
        const size_t small = smallOf(*head), best = std::min(levelFor(*head, f.px), small);
        for (const size_t i : {small, best})
          if (levels->empty() || levels->front().first != i)
            if (Result<ui::Image> img = readSongPictureLevel(f.file, *head, i); img) levels->push_back({i, std::move(*img)});
      }
      deliver([this, item = f.item, head, levels] {
        Entry& e = entries_[item];
        e.known = true, e.asking = false;
        if (head == nullptr) return;  // (what there was before is still good to see)
        dropAll(e);
        e.head = head;
        ++e.reading, ++version_;
        for (auto& [i, img] : *levels) e.levels[i].state = Level::State::Read, e.levels[i].image = std::move(img);
      });
    });
  sweep(map);
  // Only what is new is said: which ones, and as what; not that one of them is larger now.
  if (maker_ == nullptr || !more) return;
  std::stable_sort(want.begin(), want.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
  for (const uint32_t i : wanted_) entries_[i].wants.reset();
  wanted_.clear();
  std::vector<Wanted> list;
  for (const auto& [px, i] : want) {
    const SongItem& it = map[i];
    entries_[i].wants = Of{stampOf(it), lookText_, steps};
    wanted_.push_back(i);
    list.push_back({i, it.key.path, fileOf(it), stampOf(it), lookText_, steps});
  }
  asks_ += list.size();
  maker_->make(std::move(list), look_, canvas);
}

// (The one it was at when it was told of others: it may be in the look, or of the file, of before, and what is wanted now is still to come.)
void SongPictures::made(const Wanted& w, bool ok) {
  const auto found = entries_.find(w.item);
  if (found == entries_.end()) return;
  Entry& e = found->second;
  e.made = Of{w.of, w.look, w.shape};
  if (e.wants == e.made) e.wants.reset(), std::erase(wanted_, w.item);
  if (ok) e.file = w.file, e.known = false;  // (another one now)
  if (changed_) changed_();
}

void SongPictures::ask(uint32_t item, Entry& e, size_t level) {
  e.levels[level].state = Level::State::Asked;
  ++loading_;
  run([this, item, level, reading = e.reading, file = e.file, head = e.head] {
    auto img = std::make_shared<Result<ui::Image>>(readSongPictureLevel(file, *head, level));
    deliver([this, item, level, reading, img] {
      --loading_;
      Entry& to = entries_[item];
      if (to.reading != reading) return;
      Level& l = to.levels[level];
      if (l.state != Level::State::Asked) return;
      l.state = *img ? Level::State::Read : Level::State::Failed;
      if (*img) l.image = std::move(**img);
    });
  });
}

void SongPictures::stop() {
  if (wanted_.empty()) return;
  for (const uint32_t i : wanted_) entries_[i].wants.reset();
  wanted_.clear();
  if (maker_ != nullptr) maker_->make({}, look_, {});
}

// The pictures of songs that are gone: an .als has another file id each time Live saves it.
void SongPictures::sweep(const library::SongMap& map) {
  if (map.items().empty() || std::exchange(swept_, true)) return;
  auto known = std::make_shared<std::set<std::filesystem::path>>();
  for (const SongItem& it : map.items())
    if (it.kind != SongKind::Folder) known->insert(fileOf(it).filename());
  run([dir = dir_, known] {
    std::error_code ec;
    const auto before = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24 * kKeptDays);
    for (std::filesystem::directory_iterator f(dir, ec), end; !ec && f != end; f.increment(ec)) {
      std::error_code no;
      const bool note = f->path().extension() == ".no";  // the maker's, of one that could not be drawn (it counts for less long than this)
      if ((!note && (f->path().extension() != ".pqi" || known->contains(f->path().filename()))) || !f->is_regular_file(no)) continue;
      if (const auto at = f->last_write_time(no); !no && at < before) std::filesystem::remove(f->path(), no);
    }
  });
}

void SongPictures::rest() {
  stop();
  for (auto& [item, e] : entries_)
    for (size_t i = 0; i < kLevels; ++i)
      if (e.levels[i].texture != 0 || (e.levels[i].state == Level::State::Read && e.head && i < smallOf(*e.head))) drop(e, i);
  for (; pages_.size() > kPagesKept; pages_.pop_back()) {
    for (size_t i = (pages_.size() - 1) * kPerPage; i < cells_.size(); ++i)
      if (cells_[i].item != kNoItem) drop(entries_[cells_[i].item], cells_[i].level);
    cells_.resize((pages_.size() - 1) * kPerPage);
    if (pool_) pool_->destroy(pages_.back());
  }
}

// ---- what is shown --------------------------------------------------------------------------------------------------

void SongPictures::drop(Entry& e, size_t level) {
  Level& l = e.levels[level];
  if (l.state == Level::State::Up && l.texture != 0) {
    if (pool_) pool_->destroy(l.texture);
    --own_;
    if (e.head) bytes_ -= uint64_t{4} * e.head->levels[level].w * e.head->levels[level].h;
  } else if (l.state == Level::State::Up && l.cell < cells_.size()) {
    cells_[l.cell] = {};
  }
  l = {};
}

void SongPictures::dropAll(Entry& e) {
  for (size_t i = 0; i < kLevels; ++i) drop(e, i);
}

uint64_t SongPictures::ownMost() const noexcept { return std::min(kOwnBytes, kBytes - pages_.size() * kPageBytes); }

SongPictures::Room SongPictures::room() const {
  Room r{.own = kOwn - std::min(own_, kOwn)};
  uint64_t seen = bytes_;  // of those that stay
  for (const auto& [item, e] : entries_)
    for (size_t k = 0; k < kLevels; ++k)
      if (const Level& l = e.levels[k]; l.state == Level::State::Up && l.texture != 0 && l.used + 1 < frame_)
        ++r.own, seen -= uint64_t{4} * e.head->levels[k].w * e.head->levels[k].h;
  r.bytes = ownMost() - std::min(ownMost(), seen);
  for (const Cell& c : cells_)
    if (c.item == kNoItem || entries_.at(c.item).levels[c.level].used + 1 < frame_) ++r.cells;
  const uint64_t taken = pages_.size() * kPageBytes + seen;
  if (pages_.size() < mostPages_ && taken < kBytes) r.cells += kPerPage * std::min<size_t>(mostPages_ - pages_.size(), (kBytes - taken) / kPageBytes);
  return r;
}

bool SongPictures::dropUnseen() {
  Entry* of = nullptr;
  size_t which = 0;
  uint64_t oldest = frame_;
  for (auto& [i, other] : entries_)
    for (size_t k = 0; k < kLevels; ++k)
      if (const Level& o = other.levels[k]; o.state == Level::State::Up && o.texture != 0 && o.used + 1 < oldest) of = &other, which = k, oldest = o.used;
  if (of == nullptr) return false;
  drop(*of, which);
  return true;
}

// A cell that is free, one of another page, or the one that was not seen for the longest. None: all of them are being looked at.
std::optional<size_t> SongPictures::freeCell(ui::TexturePool& pool) {
  if (full_ == frame_) return std::nullopt;  // (looked for in this frame already)
  for (size_t i = 0; i < cells_.size(); ++i)
    if (cells_[i].item == kNoItem) return i;
  if (pages_.size() < mostPages_) {
    const uint64_t with = (pages_.size() + 1) * kPageBytes;
    while (with + bytes_ > kBytes && dropUnseen()) {}
    if (with + bytes_ <= kBytes) {
      if (auto t = pool.create(kPageW, kPageH, ui::TextureFilter::Linear)) {
        const size_t at = cells_.size();
        pages_.push_back(*t);
        cells_.resize(at + kPerPage);
        return at;
      }
      mostPages_ = pages_.size();
    }
  }
  size_t at = 0;
  uint64_t oldest = frame_;
  for (size_t i = 0; i < cells_.size(); ++i)
    if (const uint64_t used = entries_[cells_[i].item].levels[cells_[i].level].used; used + 1 < oldest) at = i, oldest = used;
  if (oldest == frame_) {
    full_ = frame_;
    return std::nullopt;
  }
  drop(entries_[cells_[at].item], cells_[at].level);
  return at;
}

bool SongPictures::upload(uint32_t item, Entry& e, size_t level, ui::TexturePool& pool) {
  Level& l = e.levels[level];
  const uint64_t bytes = l.image.rgba.size();
  if (frameBytes_ > 0 && frameBytes_ + bytes > kFrameBytes) return coming_ = true, false;
  const auto noRoom = [&] {
    l = {};
    l.state = Level::State::NoRoom;  // (look() has it read again when there is some)
    return false;
  };
  if (std::max(l.image.width, l.image.height) <= kCell) {
    const std::optional<size_t> cell = freeCell(pool);
    if (!cell) return noRoom();
    const size_t at = *cell;
    ui::Image img = std::exchange(l.image, {});
    l.state = Level::State::Failed;
    frameBytes_ += bytes;
    std::vector<uint8_t> px(size_t{4} * kCellW * kCellH);
    for (uint32_t half = 0; half <= kHalves; ++half) {
      if (half > 0) img = halved(img);
      const auto [x, y0] = placeOf(half);
      for (uint32_t y = 0; y < img.height; ++y) std::copy_n(img.pixel(0, y), size_t{4} * img.width, px.data() + size_t{4} * (size_t{kCellW} * (y0 + y) + x));
    }
    const auto col = static_cast<uint32_t>(at % kPerPage % kPerRow), row = static_cast<uint32_t>(at % kPerPage / kPerRow);
    if (!pool.update(pages_[at / kPerPage], {col * kCellW, row * kCellH, kCellW, kCellH}, px)) return false;
    cells_[at] = {item, level};
    l.cell = static_cast<uint32_t>(at), l.texture = 0;
  } else {
    while (own_ >= kOwn || (own_ > 0 && bytes_ + bytes > ownMost()))
      if (!dropUnseen()) return noRoom();
    const ui::Image img = std::exchange(l.image, {});
    l.state = Level::State::Failed;
    frameBytes_ += bytes;
    auto t = pool.create(img, ui::TextureFilter::Linear);
    if (!t) return false;
    l.texture = *t;
    ++own_, bytes_ += bytes;
  }
  l.state = Level::State::Up;
  l.used = frame_;
  return true;
}

SongPictures::Shown SongPictures::shown(uint32_t item, float px, ui::TexturePool& pool) {
  if (pool_.get() != &pool) {  // (another renderer: its textures went with it)
    for (auto& [i, e] : entries_)
      for (size_t k = 0; k < kLevels; ++k)
        if (e.levels[k].state == Level::State::Up) drop(e, k);
    if (pool_)
      for (const ui::TextureId t : pages_) pool_->destroy(t);
    pages_.clear(), cells_.clear();
    mostPages_ = kPages, full_ = 0;
    pool_ = pool.share();
  }
  const auto found = entries_.find(item);
  if (found == entries_.end() || !found->second.head) return {};
  Entry& e = found->second;
  const SongPictureHead& h = *e.head;
  const size_t small = smallOf(h), best = std::min(levelFor(h, px), small);
  // The one that fits; else the next larger, else the next smaller one there is.
  const auto there = [&](size_t i) {
    if (e.levels[i].state == Level::State::Read) (void)upload(item, e, i, pool);
    return e.levels[i].state == Level::State::Up;
  };
  size_t i = best;
  if (!there(i)) {
    i = kLevels;
    for (size_t k = best; k-- > 0 && i == kLevels;)
      if (e.levels[k].state == Level::State::Up) i = k;
    for (size_t k = best + 1; k <= small && i == kLevels; ++k)
      if (there(k)) i = k;
    if (i == kLevels) return {};
  }
  Level& l = e.levels[i];
  l.used = frame_;
  if (i != small && e.levels[small].state == Level::State::Up) e.levels[small].used = frame_;
  Shown s;
  s.head = &h;
  if (l.texture != 0) {
    s.texture = l.texture, s.uv = {0.0f, 0.0f, 1.0f, 1.0f};
  } else {
    const size_t at = l.cell;
    uint32_t w = h.levels[i].w, tall = h.levels[i].h, half = 0;
    for (; half < kHalves && static_cast<float>((w + 1) / 2) >= kEnough * px; ++half) w = (w + 1) / 2, tall = (tall + 1) / 2;
    const auto [px0, py0] = placeOf(half);
    const auto x = static_cast<float>(at % kPerPage % kPerRow * kCellW + px0), y = static_cast<float>(at % kPerPage / kPerRow * kCellH + py0);
    s.texture = pages_[at / kPerPage];
    s.uv = {x / kPageW, y / kPageH, (x + static_cast<float>(w)) / kPageW, (y + static_cast<float>(tall)) / kPageH};
  }
  if (post_) {
    const double now = seconds();
    if (e.since < 0.0) e.since = now;
    s.much = static_cast<float>(std::clamp((now - e.since) / kComing, 0.0, 1.0));
    coming_ = coming_ || s.much < 1.0f;
  }
  return s;
}

// ---- the thread -----------------------------------------------------------------------------------------------------

void SongPictures::deliver(std::function<void()> result) {
  {
    const std::lock_guard lock(mutex_);
    results_.push_back(std::move(result));
  }
  if (post_)
    post_([this, life = std::weak_ptr<bool>(alive_)] {
      if (const auto alive = life.lock(); alive && *alive) take();
    });
}

void SongPictures::take() {
  std::deque<std::function<void()>> all;
  {
    const std::lock_guard lock(mutex_);
    all.swap(results_);
  }
  for (const auto& f : all) f();
  if (!all.empty() && changed_) changed_();
}

void SongPictures::run(std::function<void()> job) {
  if (!post_) return job();
  {
    const std::lock_guard lock(mutex_);
    jobs_.push_back(std::move(job));
  }
  if (!thread_.joinable()) thread_ = std::thread([this] { work(); });
  wake_.notify_one();
}

void SongPictures::work() {
  std::unique_lock lock(mutex_);
  for (;;) {
    wake_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
    if (stop_) return;
    const std::function<void()> job = std::move(jobs_.front());
    jobs_.pop_front();
    lock.unlock();
    job();
    lock.lock();
  }
}

}  // namespace pq::views
