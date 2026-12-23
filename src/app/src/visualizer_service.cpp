// VS.1: pq/app/visualizer_service.h describes it.
#include "pq/app/visualizer_service.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <limits>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <utility>

#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/document/audibility.h"
#include "pq/document/paint_eq.h"
#include "pq/dsp/source_analyzer.h"
#include "pq/engine/source_taps.h"
#include "visualizer_revisions.h"

namespace pq::app {

namespace {

constexpr double kTurnSeconds = 1.0 / 60.0;
constexpr double kStillSeconds = 0.06;     // stopped, and no audio for this long: the engine sleeps
constexpr double kStalledSeconds = 0.5;    // playing, and no audio for this long: the device is gone
constexpr double kRingSeconds = 0.6;       // what a ring holds at least
constexpr double kLookedSeconds = 1.0;     // the newest column is kept for the UI this long after it last asked
constexpr uint32_t kRead = 1024;
static_assert(dsp::PrintStore::Config{}.maxSources >= engine::kMaxSourceSlots);  // no track is left out

double seconds() noexcept {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

}  // namespace

// ---- Solo ------------------------------------------------------------------------------------------------------------------

std::vector<uint32_t> tracksChangedBySolo(const doc::Project& p) {
  const doc::AudibilityMap heard = doc::computeAudibility(p, {.ignoreMute = true});
  std::vector<uint32_t> out;
  if (!heard.anySolo()) return out;
  // Every track: whether the solo leaves its own gate as it was (`open`), and whether what reaches its mixer is whole.
  struct Node {
    const doc::Track* track;
    uint32_t parent;
    bool open, whole;
  };
  std::vector<Node> nodes;
  std::unordered_map<uint32_t, uint32_t> at, device;  // track id, device id → node
  doc::forEachTrack(p, [&](const doc::Track& t, const doc::Track* parent) {
    const auto i = static_cast<uint32_t>(nodes.size());
    const uint32_t up = parent != nullptr ? at.at(parent->id.value) : engine::kNoSourceSlot;
    bool open = true, whole = true;
    if (t.kind == doc::TrackKind::Master) {
      whole = false;
    } else if (t.kind == doc::TrackKind::Return) {
      open = !heard.anyReturnSolo() || t.mixer.solo;
      whole = !heard.anyMainSolo();  // the silenced tracks' sends are closed
    } else {
      open = heard.anyMainSolo() && ((t.mixer.solo && t.active) || (up != engine::kNoSourceSlot && nodes[up].open));
    }
    nodes.push_back({&t, up, open, whole});
    at.emplace(t.id.value, i);
    for (const doc::DevicePtr& d : t.devices) device.emplace(d->id.value, i);
  });
  // What each track hears of others: a sum hears their `out` (gate and all), a cable what is before their mixer.
  struct Edge {
    uint32_t from, to;
    bool sum;
  };
  std::vector<Edge> edges;
  auto node = [&](const auto& map, uint32_t id) {
    const auto it = map.find(id);
    return it != map.end() ? it->second : engine::kNoSourceSlot;
  };
  for (uint32_t i = 0; i < nodes.size(); ++i) {
    const doc::Track& t = *nodes[i].track;
    if (!t.active || t.kind == doc::TrackKind::Master) continue;
    const doc::Output& o = t.mixer.output;
    const uint32_t to = o.kind == doc::OutputKind::Default ? nodes[i].parent
                        : o.kind == doc::OutputKind::Track ? node(at, o.track.value) : engine::kNoSourceSlot;
    if (to != engine::kNoSourceSlot) edges.push_back({i, to, true});
    for (const doc::DevicePtr& d : t.devices)
      if (doc::isBusReturnDevice(*d))
        if (const uint32_t r = node(at, doc::busOf(*d).value); r != engine::kNoSourceSlot && r != i) edges.push_back({r, i, false});
  }
  for (const doc::Wire& w : doc::wiresOf(p)) {
    const uint32_t from = w.fromNoteSource() ? node(at, w.noteSource.value) : w.fromMixerOut() ? node(at, w.mixerOut.value) : node(device, w.from.value);
    const uint32_t to = w.toMixer() ? node(at, w.mixer.value) : w.toRecordInput() ? node(at, w.recordInput.value) : node(device, w.to.value);
    if (from != engine::kNoSourceSlot && to != engine::kNoSourceSlot && from != to) edges.push_back({from, to, false});
  }
  for (bool moved = true; moved;) {
    moved = false;
    for (const Edge& e : edges) {
      const Node& f = nodes[e.from];
      if (!nodes[e.to].whole || (f.whole && (f.open || !e.sum))) continue;
      nodes[e.to].whole = false;
      moved = true;
    }
  }
  for (const Node& n : nodes)
    if (n.track->kind != doc::TrackKind::Master && !(n.open && n.whole)) out.push_back(n.track->id.value);
  std::sort(out.begin(), out.end());
  return out;
}

// ---- The worker ------------------------------------------------------------------------------------------------------------------

// The newest column of a source, for the UI.
struct VisualizerService::Fresh {
  std::atomic<double> asked{-1e9};  // when the UI last looked at it
  std::mutex mutex;
  dsp::SourceColumn column;  // mutex; silent: none
  uint64_t serial = 0;       // mutex
};

class VisualizerService::Worker {
public:
  // From tap frame `from` on: printed at `revision`, or not at all, `latency` frames late.
  struct State {
    double from = 0.0;
    uint32_t revision = kLooseRevision;  // kLooseRevision: only where nothing is printed at `current` or later
    bool print = false;
    double latency = 0.0;
    uint32_t current = 0;
    bool sameAs(const State& o) const noexcept { return revision == o.revision && print == o.print && latency == o.latency && current == o.current; }
  };
  struct Add {
    uint32_t slot = 0;
    std::shared_ptr<engine::SourceTap> tap;
    std::shared_ptr<Fresh> fresh;
    State state;
  };

  Worker(dsp::PrintStore& store, bool thread, double landSeconds, std::function<void()> notify)
      : store_(store), notify_(std::move(notify)), threaded_(thread), landSeconds_(landSeconds) {
    if (thread) thread_ = std::thread([this] { run(); });
  }
  ~Worker() {
    {
      std::lock_guard lock(mutex_);
      quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
  }

  // ---- UI thread: done by the worker at its next turn, in this order ----
  void open(std::shared_ptr<engine::SourceClock> clock, double rate) {
    post([this, clock = std::move(clock), rate] {
      drop();
      clock_ = clock;
      kernel_ = std::make_unique<dsp::SourceKernel>(rate);
      print_ = std::make_unique<dsp::PrintClock>();
      end_ = playedTo_ = 0;
      still_ = true;
      playing_ = false;
      frame_.store(0, std::memory_order_relaxed);
    });
  }
  void close() {
    post([this] { drop(); });
  }
  void add(Add a) {
    post([this, a = std::move(a)] {
      remove(a.slot);
      Source s;
      s.slot = a.slot;
      s.tap = a.tap;
      s.fresh = a.fresh;
      s.states = {a.state};
      s.states[0].from = -1e18;
      sources_.push_back(std::move(s));
    });
  }
  // Its track is gone: so is its print.
  void clear(uint32_t slot) {
    post([this, slot] {
      remove(slot);
      store_.clear(slot);
    });
  }
  void state(uint32_t slot, const State& next) {
    post([this, slot, next] {
      for (Source& s : sources_)
        if (s.slot == slot) {
          s.states.push_back(next);
          s.states.back().from = std::max(next.from, s.states[s.states.size() - 2].from);
        }
    });
  }
  void compare(doc::Snapshot p, std::vector<doc::DeviceId> plugins, uint64_t serial) {
    {
      std::lock_guard lock(mutex_);
      compare_ = std::move(p);
      comparePlugins_.insert(comparePlugins_.end(), plugins.begin(), plugins.end());
      compareSerial_ = serial;
    }
    cv_.notify_all();
  }
  // The tracks the documents compared so far changed, and those of which only exact EQs did (a track may be in both);
  // the newest of the documents. False: nothing new.
  bool compared(uint64_t& serial, std::vector<uint32_t>& tracks, std::vector<uint32_t>& painted) {
    std::lock_guard lock(mutex_);
    if (compared_ == serial) return false;
    serial = compared_;
    tracks = std::exchange(changedTracks_, {});
    painted = std::exchange(paintedTracks_, {});
    return true;
  }
  // Until off the UI is notified (it waits for an edit to land): at every turn, after Options::landSeconds six times in as
  // long (a big JIT image or sample is on its way; a circuit with an error never lands).
  void remind(bool on) {
    if (!on && !remind_.load(std::memory_order_relaxed)) return;
    {
      std::lock_guard lock(mutex_);
      remindUntil_ = seconds() + landSeconds_;
      remind_.store(on, std::memory_order_relaxed);
    }
    cv_.notify_all();
  }
  // Audio came in while the worker waited without a timeout.
  void poke(const engine::SourceClock& clock) {
    if (!parked_.load(std::memory_order_relaxed) || clock.frame.load(std::memory_order_acquire) == frame_.load(std::memory_order_relaxed)) return;
    { std::lock_guard lock(mutex_); }
    cv_.notify_all();
  }
  bool takePrintedStill() noexcept { return printedStill_.exchange(false, std::memory_order_relaxed); }
  Stats stats() const {
    Stats s;
    s.wakeups = wakeups_.load(std::memory_order_relaxed);
    s.columns = columns_.load(std::memory_order_relaxed);
    s.transforms = transforms_.load(std::memory_order_relaxed);
    s.lost = lost_.load(std::memory_order_relaxed);
    s.compared = comparisons_.load(std::memory_order_relaxed);
    s.compareMs = compareMs_.load(std::memory_order_relaxed);
    s.parked = parked_.load(std::memory_order_relaxed);
    return s;
  }

  // ---- The worker's thread (or the caller's, without one) ----
  bool turn() {
    wakeups_.fetch_add(1, std::memory_order_relaxed);
    {
      std::lock_guard lock(mutex_);
      doing_.swap(todo_);
    }
    const bool had = !doing_.empty();
    for (const auto& f : doing_) f();
    doing_.clear();
    const bool moved = clock_ != nullptr && advance();
    const bool found = comparison();
    if (found || (printedStill_.load(std::memory_order_relaxed) && !told_)) {
      told_ = !found;
      if (notify_) notify_();
    }
    if (!printedStill_.load(std::memory_order_relaxed)) told_ = false;
    return had || moved || found;
  }

private:
  struct Source {
    uint32_t slot = 0;
    std::shared_ptr<engine::SourceTap> tap;
    std::shared_ptr<Fresh> fresh;
    std::vector<State> states;  // by `from`; the first holds from the beginning
    std::unique_ptr<dsp::SourceAnalyzer> analyzer;
    uint64_t read = 0;      // ring frames
    uint64_t shown = 0;     // analyzer->computed() of `fresh`
    bool restart = true;    // the analyser begins anew at the next frame that is read
    bool open = false;      // printed since the last flush
  };

  void post(std::function<void()> f) {
    {
      std::lock_guard lock(mutex_);
      todo_.push_back(std::move(f));
    }
    cv_.notify_all();
  }

  void run() {
    const DenormalGuard denormals;
    std::unique_lock lock(mutex_);
    auto due = [&] { return quit_ || !todo_.empty() || compare_ != nullptr; };
    while (!quit_) {
      bool reminding = remind_.load(std::memory_order_relaxed) && seconds() < remindUntil_;
      // Nothing comes in, nothing to do: no timeout. (The clock is this thread's: set and dropped in turn().)
      if (!reminding && (clock_ == nullptr || still_)) {
        parked_.store(true, std::memory_order_relaxed);
        auto woken = [&] {
          return due() || (remind_.load(std::memory_order_relaxed) && seconds() < remindUntil_) ||
                 (clock_ != nullptr && clock_->frame.load(std::memory_order_acquire) != end_);
        };
        if (remind_.load(std::memory_order_relaxed)) {
          cv_.wait_for(lock, std::chrono::duration<double>(landSeconds_ / 6.0), woken);
          reminding = remind_.load(std::memory_order_relaxed);
        } else {
          cv_.wait(lock, woken);
        }
        parked_.store(false, std::memory_order_relaxed);
        if (quit_) break;
      }
      lock.unlock();
      (void)turn();
      if (reminding && notify_) notify_();
      lock.lock();
      if (!quit_) cv_.wait_for(lock, std::chrono::duration<double>(kTurnSeconds), [&] { return quit_; });
    }
  }

  // What came in since the last turn. False: nothing did.
  bool advance() {
    // The frame count first: the pieces and the rings are ahead of it.
    const uint64_t end = clock_->frame.load(std::memory_order_acquire);
    engine::SourceClock::Piece piece;
    while (clock_->pieces.tryPop(piece)) {
      print_->push(static_cast<double>(piece.frame), piece.frames, piece.tick, piece.ticksPerFrame, piece.playing);
      playing_ = piece.playing;
      if (playing_) playedTo_ = piece.frame + piece.frames;
    }
    const double now = seconds();
    if (end == end_) {
      if (still_ || (threaded_ && now - movedAt_ < (playing_ ? kStalledSeconds : kStillSeconds))) return false;
      settle();
      return false;
    }
    end_ = end;
    frame_.store(end, std::memory_order_relaxed);
    movedAt_ = now;
    still_ = false;
    uint64_t ffts = 0;
    for (Source& s : sources_) {
      // A bus ahead of the song (a Track Delay) is read that much later: the clock must know where its frames belong.
      const double ahead = std::max(0.0, -s.states.back().latency);
      const auto wait = static_cast<uint64_t>(std::ceil(ahead));
      const uint64_t to = end > wait ? end - wait : 0;
      if (over(s, to)) {
        rest(s, to);
      } else {
        read(s, to);
        show(s, now);
      }
      if (s.analyzer != nullptr) ffts += s.analyzer->transforms();
    }
    transforms_.store(ffts, std::memory_order_relaxed);
    return true;
  }

  // Whether the song stands still and all of it that was played is printed.
  bool over(const Source& s, uint64_t to) const {
    double late = 0.0;
    for (const State& x : s.states) late = std::max(late, x.latency);
    return !playing_ && static_cast<double>(to) > static_cast<double>(playedTo_) + late + 2.0 * kernel_->delayFrames();
  }
  // Then what still comes in (a live input) is printed nowhere and shown nowhere: it is not analysed. The reading stays so
  // far behind that Play begins with full windows, as if it had been.
  void rest(Source& s, uint64_t to) {
    const uint64_t origin = s.tap->origin.load(std::memory_order_acquire), lead = 2 * uint64_t{kernel_->delayFrames()};
    if (origin == engine::SourceTap::kNever) return;
    if (!std::exchange(s.restart, true)) {
      quiet(s);
      flush(s);
    }
    s.read = to > origin + lead ? to - origin - lead : 0;
  }
  // The UI's newest column: none.
  static void quiet(Source& s) {
    const std::lock_guard lock(s.fresh->mutex);
    s.fresh->column.silent = true;
    ++s.fresh->serial;
  }

  // Analyses source `s` up to tap frame `end`.
  void read(Source& s, uint64_t end) {
    const uint64_t origin = s.tap->origin.load(std::memory_order_acquire);
    if (origin == engine::SourceTap::kNever || end <= origin + s.read) return;
    const uint64_t to = end - origin;
    if (s.restart) {
      const auto at = static_cast<double>(origin + s.read);
      if (s.analyzer == nullptr) s.analyzer = std::make_unique<dsp::SourceAnalyzer>(*kernel_, at);
      else s.analyzer->restart(at);
      s.restart = false;
      s.shown = 0;
      // Before it, nothing sounded: only the state it begins with counts.
      size_t k = s.states.size() - 1;
      while (k > 0 && s.states[k].from > at) --k;
      s.states.erase(s.states.begin(), s.states.begin() + static_cast<ptrdiff_t>(k));
      s.states[0].from = -1e18;
    }
    auto sink = [&](const dsp::SourceColumn& c) { column(s, c); };
    const uint64_t loud = s.tap->loud.load(std::memory_order_acquire);
    while (s.read < to) {
      if (s.read >= loud) {  // silence from here on: known without looking
        s.analyzer->pushSilence(to - s.read, sink);
        s.read = to;
        break;
      }
      const auto n = static_cast<uint32_t>(std::min<uint64_t>(to - s.read, kRead));
      if (s.tap->ring.read(0, s.read, n, left_.data()) == n && s.tap->ring.read(1, s.read, n, right_.data()) == n) {
        s.analyzer->push(left_.data(), right_.data(), n, sink);
        s.read += n;
        continue;
      }
      // Overwritten before it was read: the analyser's time goes on in silence, and none of that is printed.
      const uint64_t skip = std::clamp<uint64_t>(s.tap->ring.oldestReadable() + kRead, s.read + n, to) - s.read;
      unheard(s, static_cast<double>(origin + s.read), static_cast<double>(origin + s.read + skip));
      s.analyzer->pushSilence(skip, sink);
      s.read += skip;
      lost_.fetch_add(skip, std::memory_order_relaxed);
    }
  }

  // The tap frames [a, b) were lost: a stretch that is not printed, as one a solo silences (column()).
  static void unheard(Source& s, double a, double b) {
    auto stateAt = [&](double frame) {
      return std::upper_bound(s.states.begin() + 1, s.states.end(), frame, [](double f, const State& x) { return f < x.from; }) - 1;
    };
    const auto first = stateAt(a), last = stateAt(b);
    State lost = *first, after = *last;
    lost.from = a;
    lost.print = false;
    after.from = b;
    const auto at = s.states.erase(first + 1, last + 1);
    s.states.insert(at, {lost, after});
  }

  // Nothing comes in any more: what is still in the windows is printed as if silence followed.
  void settle() {
    still_ = true;
    for (Source& s : sources_) {
      finish(s);
      // Asleep, every fade and glide has ended: a step planned for a moment later holds from the next frame on.
      if (!playing_)
        for (State& x : s.states) x.from = std::min(x.from, static_cast<double>(end_));
    }
  }
  // `cut`: it sounds on, only nobody listens any more. What the windows take in of that is not known: not printed, so an
  // older print of the place stays whole.
  void finish(Source& s, bool cut = false) {
    read(s, end_);
    if (s.analyzer != nullptr && !s.restart) {
      if (cut) unheard(s, static_cast<double>(s.tap->origin.load(std::memory_order_acquire) + s.read), 1e18);
      auto sink = [&](const dsp::SourceColumn& c) { column(s, c); };
      s.analyzer->pushSilence(kernel_->delayFrames(), sink);
      s.restart = true;
      quiet(s);
    }
    flush(s);
  }
  void flush(Source& s) {
    if (!std::exchange(s.open, false)) return;
    store_.flush(s.slot);
    printedStill_.store(true, std::memory_order_relaxed);  // (while it plays the window looks by itself; once more is cheap)
  }

  void column(Source& s, const dsp::SourceColumn& c) {
    // The state it was played in. Its cells are the sound at its middle, but the windows reach further: next to a change
    // of what is heard (a solo, a lost stretch) or of where it belongs, nothing is printed.
    const double from = c.centre - 0.5 * c.frames, reach = kernel_->newestDelayFrames();
    size_t k = s.states.size() - 1;
    while (k > 0 && s.states[k].from > from) --k;
    const State now = s.states[k];
    bool print = now.print, loose = false;
    for (size_t i = 0; i < s.states.size() && print; ++i) {
      const bool ended = i + 1 < s.states.size() && s.states[i + 1].from <= c.centre - reach;
      if (ended || s.states[i].from >= c.centre + reach) continue;
      print = s.states[i].print && s.states[i].latency == now.latency;
      loose = loose || s.states[i].revision == kLooseRevision;
    }
    while (s.states.size() > 1 && s.states[1].from <= c.centre - reach) s.states.erase(s.states.begin());
    bool any = false;
    if (print)
      print_->spans(from - now.latency, from + c.frames - now.latency, [&](double a, double b) {
        store_.write(s.slot, a, b, loose ? kLooseRevision : now.revision, c, loose ? s.states.back().current : 0);
        any = true;
      });
    if (!any) {
      flush(s);
      return;
    }
    s.open = true;
    columns_.fetch_add(1, std::memory_order_relaxed);
    if (!playing_) printedStill_.store(true, std::memory_order_relaxed);
  }
  // The newest column, while the UI looks at it.
  void show(Source& s, double now) {
    if (s.analyzer == nullptr || now - s.fresh->asked.load(std::memory_order_relaxed) > kLookedSeconds) return;
    const uint64_t n = s.analyzer->computed();
    if (n == s.shown) return;
    s.shown = n;
    const std::lock_guard lock(s.fresh->mutex);
    if (s.analyzer->silent()) s.fresh->column.silent = true;
    else s.analyzer->newest(s.fresh->column);
    ++s.fresh->serial;
  }

  void remove(uint32_t slot) {
    for (Source& s : sources_)
      if (s.slot == slot) finish(s, playing_ && !still_);
    std::erase_if(sources_, [&](const Source& s) { return s.slot == slot; });
  }
  void drop() {
    if (clock_ != nullptr) (void)advance();
    for (Source& s : sources_) finish(s, playing_ && !still_);
    sources_.clear();
    clock_ = nullptr;
    still_ = true;
  }

  bool comparison() {
    doc::Snapshot p;
    std::vector<doc::DeviceId> plugins;
    uint64_t serial = 0;
    {
      std::lock_guard lock(mutex_);
      plugins = std::exchange(comparePlugins_, {});
      p = std::move(compare_);
      compare_ = nullptr;
      serial = compareSerial_;
    }
    if (p == nullptr) return false;
    const double t0 = seconds();
    std::vector<uint32_t> tracks = revisions_.changed(p, plugins), painted = revisions_.takePaintOnly();
    std::erase_if(tracks, [&](uint32_t t) { return std::binary_search(painted.begin(), painted.end(), t); });
    compareMs_.store(std::max(compareMs_.load(std::memory_order_relaxed), (seconds() - t0) * 1e3), std::memory_order_relaxed);
    comparisons_.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(mutex_);
    compared_ = serial;
    changedTracks_.insert(changedTracks_.end(), tracks.begin(), tracks.end());
    paintedTracks_.insert(paintedTracks_.end(), painted.begin(), painted.end());
    return true;
  }

  dsp::PrintStore& store_;
  const std::function<void()> notify_;
  const bool threaded_;
  const double landSeconds_;
  // Shared (mutex_).
  std::mutex mutex_;
  std::condition_variable cv_;
  bool quit_ = false;
  std::vector<std::function<void()>> todo_;
  doc::Snapshot compare_;
  std::vector<doc::DeviceId> comparePlugins_;
  uint64_t compareSerial_ = 0, compared_ = 0;
  std::vector<uint32_t> changedTracks_, paintedTracks_;
  double remindUntil_ = 0.0;
  std::atomic<bool> remind_{false}, parked_{false}, printedStill_{false};
  std::atomic<uint64_t> frame_{0};  // end_, for poke()
  std::atomic<uint64_t> wakeups_{0}, columns_{0}, transforms_{0}, lost_{0}, comparisons_{0};
  std::atomic<double> compareMs_{0.0};
  // The worker's.
  std::vector<std::function<void()>> doing_;
  std::shared_ptr<engine::SourceClock> clock_;
  std::unique_ptr<dsp::SourceKernel> kernel_;
  std::unique_ptr<dsp::PrintClock> print_;
  std::vector<Source> sources_;
  RevisionTracker revisions_;
  uint64_t end_ = 0;      // the tap frame everything was read up to
  uint64_t playedTo_ = 0; // the tap frame the song last played up to
  double movedAt_ = 0.0;
  bool still_ = true;     // nothing comes in, and what came is printed
  bool playing_ = false;  // the newest piece
  bool told_ = false;
  std::array<float, kRead> left_{}, right_{};
  std::thread thread_;
};

// ---- The UI thread's side ------------------------------------------------------------------------------------------------------

struct VisualizerService::Row {
  doc::TrackId track;
  uint32_t slot = engine::kNoSourceSlot;
  uint32_t revision = kLooseRevision + 1;  // what is printed next carries it
  uint32_t current = kLooseRevision + 1;   // what its print must carry to be up to date
  bool painted = false;      // only its exact EQs are others: a new revision with the next label()
  std::shared_ptr<const views::PaintLog> paint;
  uint32_t given = 0;        // the last revision something may have been printed at (ended())
  uint32_t labelled = 0;     // the revision `paint` goes up to
  bool print = true;         // no solo changes what is heard of it
  double delayMs = 0.0;      // its Track Delay
  Worker::State posted;      // what the worker was last told
  std::shared_ptr<engine::SourceTap> tap;  // while somebody looks
  std::shared_ptr<Fresh> fresh = std::make_shared<Fresh>();
  std::unique_ptr<dsp::SourceColumn> column;  // newest(): the UI's copy
  uint64_t serial = 0;
  uint64_t stale = ~uint64_t{0};  // the one that was there when the UI came back after not looking: old
  // `posted` holds no longer, having held for `frames`: a column carries a revision only where all its windows see of the
  // sound was heard in one state (Worker::column), so one that held for less than a long window is on none.
  void ended(double frames, double rate) noexcept {
    if (posted.print && frames >= 0.12 * rate) given = std::max(given, posted.revision);
  }
};

VisualizerService::VisualizerService(ProjectLink& link, doc::Snapshot p, Options options)
    : link_(link), opt_(std::move(options)), store_(opt_.store), doc_(std::move(p)) {
  worker_ = std::make_unique<Worker>(store_, opt_.thread, opt_.landSeconds, [this] { schedule(); });
  link_.setSourceWatch(this);
  sync(false);
}

VisualizerService::~VisualizerService() {
  link_.setSourceWatch(nullptr);
  if (looking_) close();
  worker_.reset();
}

uint64_t VisualizerService::now() const noexcept { return clock_ != nullptr ? clock_->frame.load(std::memory_order_acquire) : 0; }

void VisualizerService::schedule() {  // any thread
  if (!opt_.post || posted_->exchange(true, std::memory_order_acq_rel)) return;
  opt_.post([this, posted = std::weak_ptr<std::atomic<bool>>(posted_)] {
    if (const auto p = posted.lock()) {  // (the service still lives: both on the UI thread)
      p->store(false, std::memory_order_release);
      pump();
    }
  });
}

void VisualizerService::sync(bool reset) {
  stale_ = false;
  std::vector<Row> next;
  std::vector<views::VisualizerSource> list;
  std::vector<uint32_t> added;
  // The returns something is sent to: by a mixer (a level, or a lane on one), a Send block, a cable.
  std::vector<uint32_t> fed;
  doc::forEachTrack(*doc_, [&](const doc::Track& t, const doc::Track*) {
    for (const doc::Send& s : t.mixer.sends)
      if (s.levelDb > doc::kMinVolumeDb) fed.push_back(s.target.value);
    for (const doc::LanePtr& l : t.lanes)
      if (l->param.kind == doc::ParamKind::TrackSend) fed.push_back(l->param.target);
    for (const doc::DevicePtr& d : t.devices)
      if (doc::isBusSendDevice(*d)) fed.push_back(doc::busOf(*d).value);
  });
  for (const doc::Wire& w : doc::wiresOf(*doc_))
    if (w.toMixer()) fed.push_back(w.mixer.value);
  doc::forEachTrack(*doc_, [&](const doc::Track& t, const doc::Track* parent) {
    if (t.kind == doc::TrackKind::Master) return;
    const uint32_t slot = link_.sourceSlot(t.id);
    if (slot >= opt_.store.maxSources) return;
    Row row;
    const auto it = reset ? rows_.end() : std::find_if(rows_.begin(), rows_.end(), [&](const Row& r) { return r.track == t.id && r.slot == slot; });
    if (it != rows_.end()) {
      row = std::move(*it);
      it->slot = engine::kNoSourceSlot;
    } else {
      row.track = t.id;
      row.slot = slot;
      added.push_back(static_cast<uint32_t>(next.size()));
    }
    row.delayMs = t.mixer.trackDelayMs;
    views::VisualizerSource s;
    s.source = slot;
    s.track = t.id;
    if (parent != nullptr) s.parent = parent->id;
    s.name = t.name;
    s.rgb = t.colour.rgb;
    s.group = t.kind == doc::TrackKind::Group;
    s.isReturn = t.kind == doc::TrackKind::Return;
    s.sounds = !s.isReturn || std::find(fed.begin(), fed.end(), t.id.value) != fed.end();
    s.revision = row.current;
    s.paint = row.paint;
    next.push_back(std::move(row));
    list.push_back(std::move(s));
  });
  bool taps = false;
  for (const Row& r : rows_)  // the tracks that are gone, before a new one gets the slot
    if (r.slot != engine::kNoSourceSlot) {
      worker_->clear(r.slot);
      taps = true;
    }
  rows_ = std::move(next);
  list_ = std::move(list);
  dirty_ = true;
  if (!looking_) return;
  for (const uint32_t i : added) addTap(rows_[i]);
  if (taps || !added.empty()) publishTaps();
}

void VisualizerService::addTap(Row& r) {
  const double rate = link_.engine().config().sampleRate;
  const uint32_t block = link_.config().blockFrames;
  // Room for the UI thread to be late, and for a track that is read later (Worker::advance).
  const double hold = kRingSeconds * rate + std::max(0.0, r.delayMs) * 1e-3 * rate;
  const uint32_t capacity = std::bit_ceil(std::max(static_cast<uint32_t>(hold), 4 * std::max(block, kRead)));
  r.tap = std::make_shared<engine::SourceTap>(capacity, std::max(block, 1u));
  r.ended(std::numeric_limits<double>::infinity(), rate);
  r.posted = {0.0, r.revision, false, link_.sourceLatency(r.slot), r.current};  // nothing is printed until land() says what plays
  worker_->add({r.slot, r.tap, r.fresh, r.posted});
  landing_ = true;
}

void VisualizerService::publishTaps() {
  engine::ProjectProgram* program = link_.engine().program();
  if (program == nullptr) return;
  if (!looking_) {
    program->setSourceTaps(nullptr);
    return;
  }
  auto set = std::make_shared<engine::SourceTaps>();
  set->clock = clock_;
  set->taps.reserve(rows_.size());
  for (const Row& r : rows_) set->taps.push_back({r.slot, r.tap});
  program->setSourceTaps(std::move(set));
}

void VisualizerService::open() {
  clock_ = std::make_shared<engine::SourceClock>();
  worker_->open(clock_, link_.engine().config().sampleRate);
  for (Row& r : rows_) addTap(r);
  solo(0);
  const std::span<const doc::ParamRef> held = link_.overriddenAutomation();
  if (!std::equal(held.begin(), held.end(), overridden_.begin(), overridden_.end())) {  // (while nobody looked)
    overridden_.assign(held.begin(), held.end());
    for (Row& r : rows_) r.painted = true;  // (label() finds out which are the same)
  }
  publishTaps();
  ask();
  landing_ = true;
  worker_->remind(true);
}

void VisualizerService::close() {
  looking_ = false;
  publishTaps();
  worker_->remind(false);
  worker_->close();
  for (Row& r : rows_) r.tap = nullptr;
  clock_ = nullptr;
  landing_ = false;
}

void VisualizerService::look(bool on) {
  if (on == looking_) return;
  if (!on) {
    close();
    return;
  }
  if (stale_) sync(false);
  looking_ = true;
  open();
  pump();
}

std::span<const views::VisualizerSource> VisualizerService::sources() {
  if (stale_) sync(false);
  return list_;
}

const dsp::SourceColumn* VisualizerService::newest(uint32_t source) {
  const auto it = std::find_if(rows_.begin(), rows_.end(), [&](const Row& r) { return r.slot == source; });
  if (it == rows_.end() || !looking_) return nullptr;
  Row& r = *it;
  const double now = seconds();
  const bool back = now - r.fresh->asked.exchange(now, std::memory_order_relaxed) > kLookedSeconds;
  worker_->poke(*clock_);
  if (r.column == nullptr) r.column = std::make_unique<dsp::SourceColumn>();
  const std::lock_guard lock(r.fresh->mutex);
  if (back) r.stale = r.fresh->serial;
  if (r.fresh->serial == r.stale) return nullptr;
  if (r.fresh->serial != r.serial) {
    r.serial = r.fresh->serial;
    *r.column = r.fresh->column;
  }
  return r.column->silent ? nullptr : r.column.get();
}

void VisualizerService::onEdit(const doc::StoreEvent& e) {
  const uint64_t frame = now();  // nothing of the edit is heard before it
  doc_ = e.after;
  const bool reset = e.kind == doc::StoreEventKind::Reset;
  if (reset || e.changes.structural()) sync(reset);
  else if (e.changes.has(doc::kChangeMeta) || e.changes.has(doc::kChangeParam) || e.changes.has(doc::kChangeAutomation))
    stale_ = dirty_ = true;  // a name, a colour, a Track Delay, a send (does a return sound?): sync() when somebody asks
  if (!looking_) return;
  solo(frame);
  if (!reset) painted(*e.before, frame);
  ask();
  landing_ = true;
  editedAt_ = seconds();
  worker_->remind(true);
  schedule();
}

void VisualizerService::onEngine() {
  if (!looking_) return;
  open();
  pump();
}

void VisualizerService::solo(uint64_t frame) {
  const std::vector<uint32_t> altered = tracksChangedBySolo(*doc_);
  for (Row& r : rows_) {
    r.print = !std::binary_search(altered.begin(), altered.end(), r.track.value);
    if (r.print || !r.posted.print) continue;
    r.ended(static_cast<double>(frame) - r.posted.from, link_.engine().config().sampleRate);
    r.posted.from = static_cast<double>(frame);
    r.posted.print = false;
    worker_->state(r.slot, r.posted);
  }
}

void VisualizerService::painted(const doc::Project& before, uint64_t frame) {
  const std::span<const doc::ParamRef> held = link_.overriddenAutomation();
  const bool wires = before.wires != doc_->wires, hands = !std::equal(held.begin(), held.end(), overridden_.begin(), overridden_.end());
  for (Row& r : rows_) {
    if (!hands && (!r.posted.print || r.posted.revision == kLooseRevision)) continue;
    const doc::Track *a = doc::findTrackPtr(before, r.track), *b = doc::findTrackPtr(*doc_, r.track);
    if (a == nullptr || b == nullptr || (a == b && !wires && !hands)) continue;
    std::vector<doc::PaintEq> was = doc::paintEqs(before, r.track), is = doc::paintEqs(*doc_, r.track);
    if (hands) {
      // What an override changes is no difference of the documents.
      std::vector<doc::PaintEq> then = is;
      doc::playKnobs(then, overridden_), doc::playKnobs(was, overridden_), doc::playKnobs(is, held);
      if (!(then == is)) r.painted = landing_ = true;
    }
    if (was == is || !r.posted.print || r.posted.revision == kLooseRevision) continue;
    r.ended(static_cast<double>(frame) - r.posted.from, link_.engine().config().sampleRate);
    r.posted.from = static_cast<double>(frame);
    r.posted.revision = kLooseRevision;
    r.posted.current = r.current;
    worker_->state(r.slot, r.posted);
  }
  overridden_.assign(held.begin(), held.end());
}

void VisualizerService::label(size_t row) {
  Row& r = rows_[row];
  if (std::exchange(r.painted, false)) ++r.revision;
  if (r.labelled == r.revision) return;
  r.labelled = r.revision;
  std::vector<doc::PaintEq> now = doc::paintEqs(*doc_, r.track);
  doc::playKnobs(now, overridden_);
  // A state nothing was printed at (a step of a drag: only loosely until land()) says nothing about any column. This one takes
  // its place, else a drag of a few seconds would push out every state the song was printed at.
  const bool unused = r.paint != nullptr && r.paint->back().revision > r.given && !(r.posted.print && r.posted.revision >= r.paint->back().revision);
  const size_t states = r.paint != nullptr ? r.paint->size() - (unused ? 1 : 0) : 0;
  const std::vector<std::shared_ptr<const doc::PaintEq>>* last = states > 0 ? &(*r.paint)[states - 1].eqs : nullptr;
  std::vector<std::shared_ptr<const doc::PaintEq>> eqs;
  bool same = last != nullptr && last->size() == now.size();
  for (doc::PaintEq& e : now) {
    std::shared_ptr<const doc::PaintEq> kept;
    if (last != nullptr)
      for (const auto& x : *last)
        if (x->id == e.id && *x == e) kept = x;
    if (kept == nullptr) kept = std::make_shared<const doc::PaintEq>(std::move(e));
    same = same && kept == (*last)[eqs.size()];
    eqs.push_back(std::move(kept));
  }
  if (!same || unused) {
    auto log = std::make_shared<views::PaintLog>();
    if (states > 0) log->assign(r.paint->begin(), r.paint->begin() + static_cast<std::ptrdiff_t>(states));
    if (!same && log->size() == kPaintStates) {
      log->erase(log->begin());
      r.current = std::max(r.current, log->front().revision);
    }
    if (!same) log->push_back({r.revision, std::move(eqs)});
    r.paint = std::move(log);
  }
  list_[row].revision = r.current;
  list_[row].paint = r.paint;
  dirty_ = true;
}

void VisualizerService::onPlugins(std::span<const doc::DeviceId> devices) {
  for (const doc::DeviceId d : devices)
    if (std::find(pluginsMoved_.begin(), pluginsMoved_.end(), d) == pluginsMoved_.end()) pluginsMoved_.push_back(d);
  if (!looking_) return;
  ask();
  landing_ = true;
  worker_->remind(true);
}

void VisualizerService::ask() { worker_->compare(doc_, std::exchange(pluginsMoved_, {}), ++asked_); }

void VisualizerService::land() {
  if (!landing_ || answered_ != asked_ || !link_.editsLanded()) return;
  // Asleep, the engine has taken everything and every glide has ended, once the edit's own wake is over; the next block
  // is the first one of what is heard next.
  const bool asleep = link_.engine().asleep();
  if (asleep && seconds() - editedAt_ < 0.1) return;
  if (stale_) sync(false);
  const double rate = link_.engine().config().sampleRate;
  bool taps = false;
  for (Row& r : rows_)
    if (kRingSeconds * rate + std::max(0.0, r.delayMs) * 1e-3 * rate > r.tap->ring.capacity()) {
      addTap(r);
      taps = true;
    }
  if (taps) publishTaps();
  const double from = static_cast<double>(now()) + (asleep ? 0.0 : kSettleSeconds * rate);
  for (size_t i = 0; i < rows_.size(); ++i) label(i);  // (a row that sync() added)
  for (Row& r : rows_) {
    const Worker::State next{from, r.revision, r.print, link_.sourceLatency(r.slot), r.current};
    if (next.sameAs(r.posted)) continue;
    r.ended(std::numeric_limits<double>::infinity(), rate);
    r.posted = next;
    worker_->state(r.slot, next);
  }
  landing_ = false;
  worker_->remind(false);
}

void VisualizerService::pump() {
  if (looking_) {
    if (const auto held = link_.overriddenAutomation(); !std::equal(held.begin(), held.end(), overridden_.begin(), overridden_.end())) {
      painted(*doc_, now());  // (Re-enable Automation, a touch let go: nothing was edited)
      worker_->remind(true);
    }
    if (const uint64_t l = link_.sourceLatencySerial(); l != latencySerial_) {
      latencySerial_ = l;
      landing_ = true;
      worker_->remind(true);
    }
    std::vector<uint32_t> tracks, repainted;
    if (worker_->compared(answered_, tracks, repainted))
      for (size_t i = 0; i < rows_.size(); ++i) {
        const auto in = [&](const std::vector<uint32_t>& v) { return std::find(v.begin(), v.end(), rows_[i].track.value) != v.end(); };
        rows_[i].painted = rows_[i].painted || in(repainted);
        if (!in(tracks)) continue;
        list_[i].revision = rows_[i].current = ++rows_[i].revision;
        dirty_ = true;
      }
    if (answered_ == asked_)
      for (size_t i = 0; i < rows_.size(); ++i) label(i);
    land();
    worker_->poke(*clock_);
  }
  if (worker_->takePrintedStill()) dirty_ = true;
  if (std::exchange(dirty_, false) && changed) changed();
}

bool VisualizerService::work() {
  const bool moved = worker_->turn();
  pump();
  return moved;
}

VisualizerService::Stats VisualizerService::stats() const { return worker_->stats(); }

}  // namespace pq::app
