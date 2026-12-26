// SS.1: the songs folder of the app: song_space.h.

#include "pq/views/song_space.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <utility>

namespace pq::views {

using library::SongArrange;
using library::SongTree;

namespace {
double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}  // namespace

SongSpace::SongSpace(std::filesystem::path file, std::string folder, Poster post, std::filesystem::path pictures)
    : folder_(std::move(folder)), post_(post), state_(folder_.empty() ? State::None : State::Unread), map_(std::move(file)),
      pictures_(std::move(pictures), std::move(post), [this] {
        const std::vector<Listener*> all = listeners_;
        for (Listener* l : all)
          if (std::find(listeners_.begin(), listeners_.end(), l) != listeners_.end()) l->songPicturesChanged();
      }) {}

SongSpace::~SongSpace() {
  *alive_ = false;
  if (cancel_) cancel_->store(true);
  if (worker_.joinable()) {
    {
      const std::lock_guard lock(mutex_);
      stop_ = true;
    }
    wake_.notify_one();
    worker_.join();  // (what waits to be written is)
  }
}

void SongSpace::remember() {
  if (std::exchange(remembered_, true)) return;
  if (const Status s = map_.load(); !s.ok()) std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  if (!folder_.empty()) (void)map_.rootAt(folder_);
}

void SongSpace::setFolder(std::string folder) {
  remember();
  if (folder == folder_) return look(true);
  folder_ = std::move(folder);
  if (cancel_) cancel_->store(true);
  ++serial_;
  if (onFolder) onFolder(folder_);
  state_ = folder_.empty() ? State::None : State::Unread;
  (void)map_.rootAt(folder_);
  changed();
  look(true);
}

void SongSpace::changed() {
  const std::vector<Listener*> all = listeners_;  // (one may open a tab, which adds itself)
  for (Listener* l : all)
    if (std::find(listeners_.begin(), listeners_.end(), l) != listeners_.end()) l->songSpaceChanged();
}

void SongSpace::opened() {
  going.reset();
  const std::vector<Listener*> all = listeners_;
  for (Listener* l : all)
    if (std::find(listeners_.begin(), listeners_.end(), l) != listeners_.end()) l->songOpened();
}

bool SongSpace::afterwards(std::function<void()> fn) {
  if (!post_) return false;
  post_([alive = alive_, fn = std::move(fn)] {
    if (*alive) fn();
  });
  return true;
}

// ---- reading --------------------------------------------------------------------------------------------------------

void SongSpace::look(bool now) {
  remember();
  if (folder_.empty() || (!now && (state_ == State::Reading || seconds() - lastRead_ < again(readTook_)))) return;
  read();
}

void SongSpace::read() {
  if (cancel_) cancel_->store(true);
  cancel_ = std::make_shared<std::atomic<bool>>(false);
  const uint64_t serial = ++serial_;
  ++scans_;
  lastRead_ = seconds();
  if (state_ != State::Reading) {
    state_ = State::Reading;
    changed();
  }
  run([this, serial, cancel = cancel_, alive = alive_, folder = folder_] {
    const double start = seconds();
    SongTree tree = library::scanSongs(folder, {cancel.get(), nullptr});
    const double spent = seconds() - start;
    if (!post_) return took(serial, std::move(tree), spent);
    post_([this, serial, alive, spent, tree = std::make_shared<SongTree>(std::move(tree))] {
      if (*alive) took(serial, std::move(*tree), spent);
    });
  });
}

void SongSpace::took(uint64_t serial, SongTree tree, double itTook) {
  if (serial != serial_) return;  // (another folder meanwhile, or asked for again)
  lastRead_ = seconds(), readTook_ = itTook;
  state_ = tree.found() ? State::Ready : State::Missing;
  if (tree.found() && map_.follow(tree)) write();
  changed();
}

// ---- edits ----------------------------------------------------------------------------------------------------------

bool SongSpace::edited(bool did) {
  if (!did) return false;
  write();
  changed();
  return true;
}

bool SongSpace::move(uint32_t item, float x, float y) { return edited(map_.move(item, x, y)); }
bool SongSpace::arrange(uint32_t folder, SongArrange how) {
  return edited(map_.arrange(folder, how, static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count())));
}
bool SongSpace::resetLayout(uint32_t folder) { return edited(map_.resetLayout(folder)); }
std::optional<uint32_t> SongSpace::undo() {
  const std::optional<uint32_t> f = map_.undo();
  (void)edited(f.has_value());
  return f;
}
std::optional<uint32_t> SongSpace::redo() {
  const std::optional<uint32_t> f = map_.redo();
  (void)edited(f.has_value());
  return f;
}
void SongSpace::showLiveSets(bool on) {
  const bool was = map_.liveSets();
  map_.showLiveSets(on);
  (void)edited(on != was);
}

// ---- the worker -----------------------------------------------------------------------------------------------------

void SongSpace::write() {
  if (map_.file().empty() || map_.saveBlocked()) return;  // (load() said why)
  auto text = std::make_shared<const std::string>(map_.serialize());
  const auto job = [this, file = map_.file()] {
    std::shared_ptr<const std::string> now;
    {
      const std::lock_guard lock(mutex_);
      now = std::exchange(unwritten_, nullptr);
    }
    if (now == nullptr) return;  // (an earlier job wrote it with its own)
    if (const Status s = library::SongMap::write(file, *now); !s.ok()) std::fprintf(stderr, "pqdaw: %s\n", s.error().message.c_str());
  };
  {
    const std::lock_guard lock(mutex_);
    unwritten_ = std::move(text);
  }
  run(job);
}

void SongSpace::run(std::function<void()> job) {
  if (!post_) return job();
  {
    const std::lock_guard lock(mutex_);
    jobs_.push_back(std::move(job));
  }
  if (!worker_.joinable()) worker_ = std::thread([this] { work(); });
  wake_.notify_one();
}

void SongSpace::work() {
  std::unique_lock lock(mutex_);
  for (;;) {
    wake_.wait(lock, [this] { return stop_ || !jobs_.empty(); });
    if (jobs_.empty()) return;
    const std::function<void()> job = std::move(jobs_.front());
    jobs_.pop_front();
    lock.unlock();
    job();
    lock.lock();
  }
}

}  // namespace pq::views
