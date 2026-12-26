// VS.1: pq/app/visualizer_service.h describes it.
#include "pq/app/visualizer_service.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <thread>
#include <unordered_map>
#include <utility>

#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/document/audibility.h"
#include "pq/document/paint_eq.h"
#include "pq/document/paint_mixer.h"
#include "pq/dsp/chain_fit.h"
#include "pq/dsp/source_analyzer.h"
#include "pq/engine/source_taps.h"
#include "sleep_reasons.h"
#include "visualizer_clips.h"
#include "visualizer_revisions.h"

namespace pq::app {

namespace {

constexpr double kTurnSeconds = 1.0 / 60.0;
constexpr double kStillSeconds = 0.06;     // stopped, and no audio for this long: the engine sleeps
constexpr double kStalledSeconds = 0.5;    // playing, and no audio for this long: the device is gone
constexpr double kRingSeconds = 0.6;       // what a ring holds at least
constexpr double kLookedSeconds = 1.0;     // the newest column is kept for the UI this long after it last asked
constexpr uint32_t kRead = 1024;
// No track is left out, and the chains' three prints each come after them.
static_assert(dsp::PrintStore::Config{}.maxSources >= engine::kMaxSourceSlots + 3 * VisualizerService::kMostSums);

double seconds() noexcept {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// Whose chain (a group's, or the master's) `t` puts its `out` straight into, as the lowering routes it. `parent`: the group it is in.
doc::TrackId goesTo(const doc::Project& p, const doc::Track& t, doc::TrackId parent) {
  if (t.kind == doc::TrackKind::Master || !t.active) return {};
  const doc::TrackId master = p.master ? p.master->id : doc::TrackId{};
  const doc::Output& o = t.mixer.output;
  return o.kind == doc::OutputKind::Default ? (parent.valid() ? parent : master)
         : o.kind == doc::OutputKind::Master ? master
         : o.kind == doc::OutputKind::Track  ? o.track : doc::TrackId{};
}

}  // namespace

// ---- Solo ------------------------------------------------------------------------------------------------------------------

std::vector<uint32_t> tracksChangedBySolo(const doc::Project& p, const std::vector<doc::TrackId>* soloed) {
  const doc::AudibilityOptions how{.ignoreMute = true, .soloed = soloed};
  const doc::AudibilityMap heard = doc::computeAudibility(p, how);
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
      open = !heard.anyReturnSolo() || how.solo(t);
      whole = !heard.anyMainSolo();  // the silenced tracks' sends are closed
    } else {
      open = heard.anyMainSolo() && ((how.solo(t) && t.active) || (up != engine::kNoSourceSlot && nodes[up].open));
    }
    nodes.push_back({&t, up, open, whole});
    at.emplace(t.id.value, i);
    for (const doc::DevicePtr& d : t.devices) device.emplace(d->id.value, i);
  });
  // What each track hears of others: a sum and an Audio In from a mixer hear their `out` (gate and all), any other cable what is
  // before their mixer.
  struct Edge {
    uint32_t from, to;
    bool out;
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
    if (from != engine::kNoSourceSlot && to != engine::kNoSourceSlot && from != to) edges.push_back({from, to, w.fromMixerOut()});
  }
  for (bool moved = true; moved;) {
    moved = false;
    for (const Edge& e : edges) {
      const Node& f = nodes[e.from];
      if (!nodes[e.to].whole || (f.whole && (f.open || !e.out))) continue;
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
  // VS.12: what goes into a chain, summed: a source of its own, `slot`, made of its members' taps.
  struct Member {
    uint32_t slot = 0;
    int64_t delay = 0;  // the frames the engine holds it back for the latest one
    std::shared_ptr<engine::SourceTap> tap;
    friend bool operator==(const Member&, const Member&) = default;
  };
  struct AddSum {
    uint32_t slot = 0;
    std::vector<Member> members;
    State state;
    // What the chain makes of it: the source of what leaves it (none: that is not asked for), so many frames behind the sum, and the
    // numbers of the two prints that come of both. Those have the states of `after`: its own now is `afterState`.
    uint32_t after = engine::kNoSourceSlot, gain = 0, added = 0;
    int64_t shift = 0;
    // VS.15: the Track Delay of `after`, frames: no tap has it in it, only the places where it is printed. The two prints that come of
    // both are laid over what goes in, so they lie where that does: before the delay.
    double delay = 0.0;
    State afterState;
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
      shrinkAt_.reset();
      clock_ = clock;
      kernel_ = std::make_unique<dsp::SourceKernel>(rate);
      print_ = std::make_unique<dsp::PrintClock>();
      end_ = playedTo_ = 0;
      still_ = true;
      playing_ = false;
      loopFrom_ = loopTo_ = 0.0;
      stir(0);
      frame_.store(0, std::memory_order_relaxed);
    });
  }
  // `after` seconds from now, unless it is opened again, the prints are brought down to `bytes`.
  void close(double after, size_t bytes) {
    post([this, after, bytes] {
      drop();
      shrinkAt_ = seconds() + after, shrinkTo_ = bytes;
    });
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
      for (const auto& c : chains_)
        if (c->after == a.slot) join(*c);
    });
  }
  // The sum as it is from now on, in the place of the one there was.
  void add(AddSum a) {
    post([this, a = std::move(a)] {
      unchain(a.slot);
      remove(a.slot);
      Source s;
      s.slot = a.slot;
      s.members = a.members;
      s.fresh = std::make_shared<Fresh>();  // (nobody asks for it)
      s.states = {a.state};
      s.states[0].from = -1e18;
      s.shift = std::lround(a.state.latency);
      // From a little before now on, which its members' rings still hold, so that its windows are whole when it lands.
      const uint64_t back = 2 * uint64_t{kernel_->delayFrames()};
      s.read = end_ > back ? end_ - back : 0;
      s.cut = clock_ != nullptr && !still_;
      sources_.push_back(std::move(s));
      if (a.after == engine::kNoSourceSlot) return;
      auto c = std::make_unique<Chain>(*kernel_);
      c->before = a.slot, c->after = a.after, c->shift = a.shift, c->delay = a.delay;
      for (Source* p : {&c->gain, &c->added}) p->states = {a.afterState}, p->states[0].from = -1e18, p->states[0].latency += a.delay;
      c->gain.slot = a.gain, c->added.slot = a.added;
      join(*c);
      chains_.push_back(std::move(c));
    });
  }
  // What leaves the chain of the sum `before` is not asked for any more; the sum itself goes on without a break.
  void loosen(uint32_t before) {
    post([this, before] { unchain(before); });
  }
  // Nobody listens to it any more; its print stays.
  void stop(uint32_t slot) {
    post([this, slot] {
      unchain(slot);
      remove(slot);
    });
  }
  // Its track is gone: so is its print.
  void clear(uint32_t slot) {
    post([this, slot] {
      unchain(slot);
      remove(slot);
      store_.clear(slot);
    });
  }
  void shrink(size_t bytes) {
    post([this, bytes] {
      shrinkAt_.reset();
      store_.shrink(bytes);
    });
  }
  // OPT C3: something may sound different from here on: the passes of a loop that were analysed count no more.
  void stir() {
    post([this] { stir(end_); });
  }
  // The sources that sound the same in every pass of the loop [from, to), ticks (to ≤ from: there is none). All others never do.
  void repeats(std::vector<Repeat> who, Ticks from, Ticks to, double tail) {
    post([this, who = std::move(who), from, to, tail] {
      if (static_cast<double>(from) != loopFrom_ || static_cast<double>(to) != loopTo_) stir(end_);
      loopFrom_ = static_cast<double>(from), loopTo_ = static_cast<double>(to), tail_ = tail;
      for (Source& s : sources_) {
        const auto it = std::find_if(who.begin(), who.end(), [&](const Repeat& r) { return r.slot == s.slot; });
        s.repeats = it != who.end();
        s.settle = s.repeats ? it->settle : 0.0;
        s.stands = s.stands && s.repeats;
      }
    });
  }
  void state(uint32_t slot, const State& next) {
    post([this, slot, next] {
      stir(std::max(end_, static_cast<uint64_t>(std::max(next.from, 0.0))));
      const auto put = [&](Source& s) {
        s.states.push_back(next);
        s.states.back().from = std::max(next.from, s.states[s.states.size() - 2].from);
      };
      for (Source& s : sources_)
        if (s.slot == slot) put(s);
      for (const auto& c : chains_)
        if (c->after == slot)
          for (Source* p : {&c->gain, &c->added}) put(*p), p->states.back().latency += c->delay;
    });
  }
  // VS.31: clips that left their places in the prints, or came to them. `late`: ticks later than the song it is printed (a Track Delay).
  struct Moved {
    uint32_t slot = 0, revision = 0;  // whose print; what is printed of the song as it is now has this revision or a higher one
    Ticks late = 0;
    ClipStep step;
    std::vector<uint32_t> others;     // the slots
  };
  void clips(std::vector<Moved> all) {
    post([this, all = std::move(all)] {
      static constexpr Ticks kColumn = dsp::PrintStore::kColumnTicks;
      std::vector<uint32_t> printed, never;  // (by what a print has of them, those that left just now)
      for (const Moved& m : all) {
        const ClipStep& s = m.step;
        if (!s.left) {
          store_.show(m.slot, s.id, m.revision);
          continue;
        }
        const auto down = [&](Ticks t) { return std::max<Ticks>(t + m.late, 0) / kColumn; };
        const auto up = [&](Ticks t) { return (std::max<Ticks>(t + m.late, 0) + kColumn - 1) / kColumn; };
        dsp::PrintStore::Gone g;
        g.id = s.id, g.uncovered = s.uncovered, g.first = s.first, g.joined = s.joined, g.below = m.revision;
        g.place0 = down(s.start), g.place1 = up(s.end);
        g.tail = s.tail;
        if (s.tail) {
          g.early = g.c0 = g.c1 = down(s.from), g.until = std::max(down(s.until), g.c1);
        } else if (s.to > s.from) {
          g.c0 = s.cutLeft ? up(s.from) : down(s.from), g.early = std::min(up(s.early), g.c0);
          g.c1 = s.cutRight ? down(s.to) : up(s.to), g.until = std::max(down(s.until), g.c1);
        }
        const bool any = store_.hide(m.slot, g, m.others);
        if (s.first) (any ? printed : never).push_back(s.id);
        else if (any) printed.push_back(s.uncovered);  // (with it that comes back, too)
      }
      for (const uint32_t id : never)
        if (std::find(printed.begin(), printed.end(), id) == printed.end()) clips_.forget(id);
      printedStill_.store(true, std::memory_order_relaxed);
    });
  }
  // `from`: what the first document of all is compared with (null: nothing, it is new).
  void compare(doc::Snapshot p, std::vector<doc::DeviceId> plugins, uint64_t serial, doc::Snapshot from = nullptr) {
    {
      std::lock_guard lock(mutex_);
      compare_ = std::move(p);
      if (from != nullptr) compareFrom_ = std::move(from);
      comparePlugins_.insert(comparePlugins_.end(), plugins.begin(), plugins.end());
      compareSerial_ = serial;
    }
    cv_.notify_all();
  }
  // The tracks the documents compared so far changed, those of which only exact EQs did, and those that only hear such ones
  // (a track may be in several); the newest of the documents, and who is heard in what there. False: nothing new.
  struct Answer {
    std::vector<uint32_t> tracks, painted, fed;
    std::vector<ClipStep> clips;
    RevisionTracker::Edges edges;
  };
  bool compared(uint64_t& serial, Answer& out) {
    std::lock_guard lock(mutex_);
    if (compared_ == serial) return false;
    serial = compared_;
    out = std::exchange(answer_, {});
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
    s.standing = standing_.load(std::memory_order_relaxed);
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
    if (shrinkAt_ && seconds() >= *shrinkAt_) store_.shrink(shrinkTo_), shrinkAt_.reset();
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
  // A member of a sum while it is read.
  struct Part {
    const engine::SourceTap* tap = nullptr;
    int64_t from = 0, loud = 0;  // the sum's frame of its first one, and of the one from which on it is silent
  };
  // A column of what leaves a chain, until what was added there is known.
  struct Kept {
    double centre = 0.0;
    std::array<float, dsp::SourceColumn::kRows> power{};
  };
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
    // VS.12
    std::vector<Member> members;           // a sum: no tap of its own, `read` counts tap frames
    bool cut = false;                      // it begins in the middle of what sounds: what was before is not known, it is no silence
    std::optional<int64_t> shift;          // its windows lie on whole hops from this tap frame on (unset: from its latency on)
    int64_t grid = 0;                      // … and from which they do
    dsp::SpectraQueue* spectra = nullptr;  // they go there too
    std::vector<Kept>* kept = nullptr;     // and its columns
    // OPT C3
    bool repeats = false;   // every pass of the loop sounds like the one before, once what was before the loop has faded:
    double settle = 0.0;    // s, what its feedback takes for that
    double begun = 0.0;     // the tap frame from which on it was heard without a break
    bool stands = false;    // a whole pass of it is printed as all that follow will be,
    uint64_t stood = 0;     // … up to this frame of the song
    bool passed = false;    // and so it is not analysed now
  };
  // Both ends of a chain, window by window.
  struct Chain {
    explicit Chain(dsp::SourceKernel& k) : fit(k), rest(k) {}
    uint32_t before = 0, after = 0;
    int64_t shift = 0;
    double delay = 0.0;
    dsp::SpectraQueue in, out;
    std::vector<Kept> kept;
    dsp::ChainFit fit;
    dsp::SourceAnalyzer rest;   // makes columns of what the fit leaves
    dsp::SourceSpectra left;
    dsp::SourceColumn column;   // the one that is being printed
    std::optional<double> last;  // the centre of the newest window; none: a new stretch begins
    Source gain, added;         // their states and prints
  };
  static constexpr size_t kMostWaiting = 256;  // windows of one end the other has not come to (its latency, a turn that came late)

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
      // Nothing comes in, nothing to do: no timeout, but once after it was closed. (The clock is this thread's: set and dropped in
      // turn(), as shrinkAt_ is.)
      if (!reminding && (clock_ == nullptr || still_)) {
        parked_.store(true, std::memory_order_relaxed);
        auto woken = [&] {
          return due() || (remind_.load(std::memory_order_relaxed) && seconds() < remindUntil_) ||
                 (clock_ != nullptr && clock_->frame.load(std::memory_order_acquire) != end_);
        };
        if (remind_.load(std::memory_order_relaxed)) {
          cv_.wait_for(lock, std::chrono::duration<double>(landSeconds_ / 6.0), woken);
          reminding = remind_.load(std::memory_order_relaxed);
        } else if (shrinkAt_) {
          cv_.wait_for(lock, std::chrono::duration<double>(std::max(0.0, *shrinkAt_ - seconds())), woken);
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
      lap(piece);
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
    uint32_t standing = 0;
    for (Source& s : sources_) {  // (a sum comes after its members, but it reads their rings itself)
      // A bus ahead of the song (a Track Delay) is read that much later: the clock must know where its frames belong.
      const double ahead = std::max(0.0, -s.states.back().latency);
      const auto wait = static_cast<uint64_t>(std::ceil(ahead));
      const uint64_t to = end > wait ? end - wait : 0;
      if (over(s, to)) {
        rest(s, to);
      } else if (stands(s, to, now)) {
        rest(s, to);
        // (The place it would have been printed up to: a view draws what lies behind it as heard.)
        const double at = static_cast<double>(to) - s.states.back().latency - kernel_->delayFrames();
        print_->spans(at - 1.0, at, [&](double, double tick) { store_.followTo(s.slot, tick); });
        s.passed = true;
        ++standing;
      } else {
        read(s, to);
        show(s, now);
      }
      if (s.analyzer != nullptr) ffts += s.analyzer->transforms();
    }
    for (const auto& c : chains_) measure(*c);
    transforms_.store(ffts, std::memory_order_relaxed);
    standing_.store(standing, std::memory_order_relaxed);
    return true;
  }

  // ---- OPT C3: a loop ----
  void stir(uint64_t frame) {
    since_ = frame, lapFrom_.reset();
    for (Source& s : sources_) s.stands = false;
  }
  // Where the song goes: `p` is the next piece of it.
  void lap(const engine::SourceClock::Piece& p) {
    const bool loop = loopTo_ > loopFrom_;
    const double within = 2.0 + 2.0 * p.ticksPerFrame;  // (a jump falls on a whole frame)
    if (!p.playing || !playing_) {
      if (p.playing || playing_) stir(p.frame);
    } else if (std::fabs(p.tick - tick_) > within) {
      if (!loop || std::fabs(tick_ - loopTo_) > within || std::fabs(p.tick - loopFrom_) > within) stir(p.frame);
      else turned(p.frame);
    }
    tick_ = p.tick + p.frames * p.ticksPerFrame;
    if (loop && p.playing && tick_ > loopTo_ + within) stir(p.frame);  // (it was left)
  }
  // It went back to its start at `frame`. The pass that ends there is the one to keep if it began a whole pass after the last change,
  // when all from before had faded: the notes that ring on over the loop's end are in it.
  void turned(uint64_t frame) {
    if (lapFrom_) {
      const auto from = static_cast<double>(*lapFrom_), length = static_cast<double>(frame) - from, slack = static_cast<double>(kernel_->hopFrames());
      for (Source& s : sources_) {
        const double fades = std::max(length, std::max(tail_, s.settle) * kernel_->sampleRate());
        if (s.stands || !s.repeats || s.restart || s.spectra != nullptr || from - static_cast<double>(since_) < fades - slack) continue;
        if (s.begun + 2.0 * kernel_->delayFrames() > from || !s.states.back().print || s.states.back().revision == kLooseRevision) continue;
        s.stands = true, s.stood = frame;
      }
    }
    lapFrom_ = frame;
  }
  // Whether what comes in up to `to` is printed as it sounds, and nobody looks at its newest column. (Until all windows of the pass
  // that is kept are through, it goes on.)
  bool stands(const Source& s, uint64_t to, double now) const {
    return s.stands && s.spectra == nullptr && now - s.fresh->asked.load(std::memory_order_relaxed) > kLookedSeconds &&
           static_cast<double>(to) >= static_cast<double>(s.stood) + std::max(s.states.back().latency, 0.0) + 2.0 * kernel_->delayFrames();
  }
  // It is analysed again: from where something changed, which the ring still holds, with full windows there.
  void goOn(Source& s) {
    const uint64_t origin = originOf(s);
    const double from = static_cast<double>(since_) + std::max(s.states.back().latency, 0.0) - 2.0 * kernel_->delayFrames() - static_cast<double>(origin);
    if (!s.stands && since_ > s.stood && origin != engine::SourceTap::kNever) s.read = std::min(s.read, static_cast<uint64_t>(std::max(from, 0.0)));
    s.cut = true;  // (it sounded before that: a window that reaches back over it is not whole)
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
    const uint64_t origin = originOf(s), lead = 2 * uint64_t{kernel_->delayFrames()};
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

  // The tap frame of what `read` calls 0; kNever: nothing came yet.
  static uint64_t originOf(const Source& s) noexcept {
    if (s.tap != nullptr) return s.tap->origin.load(std::memory_order_acquire);
    const bool any = std::any_of(s.members.begin(), s.members.end(), [](const Member& m) { return m.tap->origin.load(std::memory_order_acquire) != engine::SourceTap::kNever; });
    return any ? 0 : engine::SourceTap::kNever;
  }
  // The analyser begins anew at tap frame origin + read, or up to a hop later where its windows lie on a grid. False: that is not
  // there yet.
  bool begin(Source& s, uint64_t origin, uint64_t to) {
    if (!s.restart) return true;
    // At the same places of the song in every source, or an attack is in a sum's column and not yet in its members'.
    s.grid = s.shift ? *s.shift : std::lround(s.states.back().latency);
    const auto hop = static_cast<int64_t>(kernel_->hopFrames()), over = (static_cast<int64_t>(origin + s.read) - s.grid) % hop;
    if (const int64_t skip = over > 0 ? hop - over : -over; skip != 0) s.read += static_cast<uint64_t>(skip);
    if (s.read >= to) return false;
    const auto at = static_cast<double>(origin + s.read);
    s.begun = at;
    if (s.analyzer == nullptr) s.analyzer = std::make_unique<dsp::SourceAnalyzer>(*kernel_, at);
    else s.analyzer->restart(at);
    s.analyzer->keep(s.spectra);
    s.restart = false;
    s.shown = 0;
    // Before it, nothing sounded: only the state it begins with counts.
    size_t k = s.states.size() - 1;
    while (k > 0 && s.states[k].from > at) --k;
    s.states.erase(s.states.begin(), s.states.begin() + static_cast<ptrdiff_t>(k));
    s.states[0].from = -1e18;
    if (std::exchange(s.cut, false)) lose(s, -1e17, at);  // (but where it was cut: a window that reaches back over it is not whole)
    return true;
  }
  auto sinkOf(Source& s) {
    return [this, &s](const dsp::SourceColumn& c) {
      if (s.kept != nullptr) {
        if (s.kept->size() >= kMostWaiting) s.kept->erase(s.kept->begin());
        s.kept->push_back({c.centre, c.power});
      }
      column(s, c);
    };
  }

  // Analyses source `s` up to tap frame `end`.
  void read(Source& s, uint64_t end) {
    if (std::exchange(s.passed, false)) goOn(s);
    if (s.tap == nullptr) {
      readSum(s, end);
      return;
    }
    const uint64_t origin = originOf(s);
    if (origin == engine::SourceTap::kNever || end <= origin + s.read) return;
    const uint64_t to = end - origin;
    if (!begin(s, origin, to)) return;
    auto sink = sinkOf(s);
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
      lose(s, static_cast<double>(origin + s.read), static_cast<double>(origin + s.read + skip));
      s.analyzer->pushSilence(skip, sink);
      s.read += skip;
      lost_.fetch_add(skip, std::memory_order_relaxed);
    }
  }

  // VS.12: the same of a sum. Its frame f is made of its members' frames f − delay, as in the engine.
  void readSum(Source& s, uint64_t end) {
    // A member that never sounded (its unit never ran) is silence; the others began within a block of each other.
    std::vector<Part>& parts = parts_;
    parts.clear();
    int64_t first = INT64_MAX;
    for (const Member& m : s.members) {
      const uint64_t origin = m.tap->origin.load(std::memory_order_acquire);
      if (origin == engine::SourceTap::kNever) continue;
      const int64_t from = static_cast<int64_t>(origin) + m.delay;
      parts.push_back({m.tap.get(), from, from + static_cast<int64_t>(m.tap->loud.load(std::memory_order_acquire))});
      first = std::min(first, from);
    }
    if (parts.empty()) return;
    // (cut: from where the latest of them is there on)
    if (s.restart && s.cut) first = std::max_element(parts.begin(), parts.end(), [](const Part& a, const Part& b) { return a.from < b.from; })->from;
    if (s.restart) s.read = std::max(s.read, static_cast<uint64_t>(std::max<int64_t>(0, first)));
    if (end <= s.read || !begin(s, 0, end)) return;
    auto sink = sinkOf(s);
    while (s.read < end) {
      const auto at = static_cast<int64_t>(s.read);
      if (std::all_of(parts.begin(), parts.end(), [&](const Part& p) { return at >= p.loud; })) {
        s.analyzer->pushSilence(end - s.read, sink);
        s.read = end;
        break;
      }
      const auto n = static_cast<uint32_t>(std::min<uint64_t>(end - s.read, kRead));
      left_.fill(0.0f), right_.fill(0.0f);
      bool there = true;
      for (const Part& p : parts) {
        if (at >= p.loud || at + n <= p.from) continue;
        const auto skip = static_cast<uint32_t>(std::max<int64_t>(0, p.from - at));
        const auto frame = static_cast<uint64_t>(std::max<int64_t>(0, at - p.from));
        const uint32_t want = n - skip;
        there = there && p.tap->ring.read(0, frame, want, partLeft_.data()) == want && p.tap->ring.read(1, frame, want, partRight_.data()) == want;
        if (!there) break;
        for (uint32_t i = 0; i < want; ++i) left_[skip + i] += partLeft_[i], right_[skip + i] += partRight_[i];
      }
      if (there) {
        s.analyzer->push(left_.data(), right_.data(), n, sink);
        s.read += n;
        continue;
      }
      // One of them was overwritten: that stretch of the sum is not known. On from where it is again.
      int64_t next = at + n;
      for (const Part& p : parts) next = std::max(next, p.from + static_cast<int64_t>(p.tap->ring.oldestReadable()) + kRead);
      const uint64_t skip = std::min(static_cast<uint64_t>(next), end) - s.read;
      lose(s, static_cast<double>(s.read), static_cast<double>(s.read + skip));  // (lost_ counts them where they were lost)
      s.analyzer->pushSilence(skip, sink);
      s.read += skip;
    }
  }

  // ---- VS.12: a chain ----
  Source* find(uint32_t slot) noexcept {
    const auto it = std::find_if(sources_.begin(), sources_.end(), [&](const Source& s) { return s.slot == slot; });
    return it != sources_.end() ? &*it : nullptr;
  }
  // Both ends hand their windows over from now on, cut alike.
  void join(Chain& c) {
    Source* b = find(c.before);
    if (b != nullptr) b->spectra = &c.in;
    Source* a = find(c.after);
    if (a == nullptr || b == nullptr) return;
    a->spectra = &c.out, a->kept = &c.kept;
    a->shift = b->shift.value_or(0) + c.shift;
    if ((a->grid - *a->shift) % static_cast<int64_t>(kernel_->hopFrames()) == 0) {
      if (a->analyzer != nullptr) a->analyzer->keep(&c.out);
      return;
    }
    if (a->analyzer == nullptr || a->restart) return;
    // Its windows lie elsewhere: it begins anew where it is. What reaches across that is not whole: not printed.
    read(*a, end_);
    const auto at = static_cast<double>(originOf(*a) + a->read);
    unheard(*a, at, at + 1.0);
    auto sink = sinkOf(*a);
    a->analyzer->keep(nullptr);
    a->analyzer->pushSilence(kernel_->delayFrames(), sink);
    a->restart = a->cut = true;
  }
  void unchain(uint32_t before) {
    for (const auto& c : chains_) {
      if (c->before != before) continue;
      if (Source* a = find(c->after)) {
        a->spectra = nullptr, a->kept = nullptr;
        a->shift.reset();
        if (a->analyzer != nullptr) a->analyzer->keep(nullptr);
      }
      if (Source* b = find(c->before)) {
        b->spectra = nullptr;
        if (b->analyzer != nullptr) b->analyzer->keep(nullptr);
      }
      endStretch(*c);
    }
    std::erase_if(chains_, [&](const auto& c) { return c->before == before; });
  }
  // What came of both ends since: the gain, and what is left.
  void measure(Chain& c) {
    const double hop = kernel_->hopFrames();
    while (!c.in.empty() && !c.out.empty()) {
      const double at = c.out.front().centre, off = c.in.front().centre + static_cast<double>(c.shift) - at;
      if (off < -0.5) c.in.pop();
      else if (off > 0.5) c.out.pop();
      if (std::fabs(off) > 0.5) continue;
      if (!whole(c.gain, at)) {  // (one of them began or was cut in it: the two do not hold the same sound)
        c.in.pop(), c.out.pop();
        continue;
      }
      if (c.last && std::fabs(at - *c.last - hop) > 0.5) endStretch(c);
      if (!c.last) {
        c.fit.restart();
        c.rest.restart(at);
      }
      c.last = at;
      c.fit.step(c.in.front(), c.out.front(), c.left, gains_.data());
      c.in.pop(), c.out.pop();
      // (Nothing goes in: the last gain stands, and is printed. A pause of zeros would be part of the mean the coarse columns are.)
      c.column.centre = at, c.column.frames = hop, c.column.silent = false;
      static const float unit = std::pow(10.0f, 0.1f * views::VisualizerChain::kGainDb);
      for (uint32_t r = 0; r < dsp::SourceColumn::kRows; ++r) c.column.power[r] = gains_[r] * unit;
      c.column.side.fill(0.0f), c.column.width.fill(0.0f);
      column(c.gain, c.column);
      c.rest.pushSpectra(c.left, [&](const dsp::SourceColumn& x) { left(c, x); });
    }
    while (c.in.size() > kMostWaiting) c.in.pop();
    while (c.out.size() > kMostWaiting) c.out.pop();
  }
  // A column of what is left, less what the fit cannot be sure of.
  void left(Chain& c, const dsp::SourceColumn& x) {
    size_t k = 0;
    while (k < c.kept.size() && c.kept[k].centre < x.centre - 0.5) ++k;
    c.kept.erase(c.kept.begin(), c.kept.begin() + static_cast<ptrdiff_t>(k));
    c.column = x;
    if (!x.silent && !c.kept.empty() && std::fabs(c.kept.front().centre - x.centre) < 0.5) c.fit.settle(c.kept.front().power.data(), c.column);
    column(c.added, c.column);
  }
  // Its ends stopped: what is still in the windows.
  void endStretch(Chain& c) {
    if (!c.last) return;
    c.left.main = c.left.low = false;
    for (uint32_t i = 0; i < dsp::SourceKernel::kReachCols; ++i) c.rest.pushSpectra(c.left, [&](const dsp::SourceColumn& x) { left(c, x); });
    c.last.reset();
    flush(c.gain);
    flush(c.added);
  }
  // unheard(), for all that is made of `s`.
  void lose(Source& s, double a, double b) {
    unheard(s, a, b);
    s.stands = false, s.begun = b;
    for (const auto& c : chains_) {
      if (c->before != s.slot && c->after != s.slot) continue;
      const double late = c->before == s.slot ? static_cast<double>(c->shift) : 0.0;
      unheard(c->gain, a + late, b + late);
      unheard(c->added, a + late, b + late);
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
    standing_.store(0, std::memory_order_relaxed);
    // Asleep, every fade and glide has ended: a step planned for a moment later holds from the next frame on.
    const auto over = [&](Source& s) {
      if (!playing_)
        for (State& x : s.states) x.from = std::min(x.from, static_cast<double>(end_));
    };
    for (Source& s : sources_) finish(s);
    for (const auto& c : chains_) measure(*c), endStretch(*c), over(c->gain), over(c->added);
    for (Source& s : sources_) over(s);
  }
  // `cut`: it sounds on, only nobody listens any more. What the windows take in of that is not known: not printed, so an
  // older print of the place stays whole.
  void finish(Source& s, bool cut = false) {
    read(s, end_);
    if (s.analyzer != nullptr && !s.restart) {
      if (cut) lose(s, static_cast<double>(originOf(s) + s.read), 1e18);
      auto sink = sinkOf(s);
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

  // Whether all of a window around `centre` was heard, and counts (column()).
  bool whole(const Source& s, double centre) const noexcept {
    const double reach = kernel_->newestDelayFrames();
    for (size_t i = 0; i < s.states.size(); ++i)
      if (!s.states[i].print && s.states[i].from < centre + reach && !(i + 1 < s.states.size() && s.states[i + 1].from <= centre - reach)) return false;
    return true;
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
    store_.follow(s.slot);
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
    for (const auto& c : chains_) measure(*c), endStretch(*c);
    chains_.clear();
    sources_.clear();
    clock_ = nullptr;
    still_ = true;
  }

  bool comparison() {
    doc::Snapshot p, from;
    std::vector<doc::DeviceId> plugins;
    uint64_t serial = 0;
    {
      std::lock_guard lock(mutex_);
      plugins = std::exchange(comparePlugins_, {});
      p = std::exchange(compare_, nullptr);
      from = std::exchange(compareFrom_, nullptr);
      serial = compareSerial_;
    }
    if (p == nullptr) return false;
    const double t0 = seconds();
    using Master = RevisionTracker::Master;
    if (from != nullptr && revisions_.last() == nullptr) (void)revisions_.changed(from);
    const doc::Snapshot before = revisions_.last();
    std::vector<uint32_t> tracks = revisions_.changed(p, plugins), painted = revisions_.takePaintOnly(), fed = revisions_.takeFed();
    std::erase_if(tracks, [&](uint32_t t) { return std::binary_search(painted.begin(), painted.end(), t) || std::binary_search(fed.begin(), fed.end(), t); });
    if (const Master m = revisions_.takeMaster(); m != Master::Same)
      (m == Master::PaintOnly ? painted : m == Master::Fed ? fed : tracks).push_back(p->master->id.value);
    std::vector<ClipStep> clips = clips_.changed(before, p, revisions_.edges());
    compareMs_.store(std::max(compareMs_.load(std::memory_order_relaxed), (seconds() - t0) * 1e3), std::memory_order_relaxed);
    comparisons_.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard lock(mutex_);
    compared_ = serial;
    answer_.tracks.insert(answer_.tracks.end(), tracks.begin(), tracks.end());
    answer_.painted.insert(answer_.painted.end(), painted.begin(), painted.end());
    answer_.fed.insert(answer_.fed.end(), fed.begin(), fed.end());
    std::move(clips.begin(), clips.end(), std::back_inserter(answer_.clips));
    answer_.edges = revisions_.edges();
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
  doc::Snapshot compare_, compareFrom_;
  std::vector<doc::DeviceId> comparePlugins_;
  uint64_t compareSerial_ = 0, compared_ = 0;
  Answer answer_;
  double remindUntil_ = 0.0;
  std::atomic<bool> remind_{false}, parked_{false}, printedStill_{false};
  std::atomic<uint64_t> frame_{0};  // end_, for poke()
  std::atomic<uint64_t> wakeups_{0}, columns_{0}, transforms_{0}, lost_{0}, comparisons_{0};
  std::atomic<double> compareMs_{0.0};
  std::atomic<uint32_t> standing_{0};
  // The worker's.
  std::vector<std::function<void()>> doing_;
  std::shared_ptr<engine::SourceClock> clock_;
  std::unique_ptr<dsp::SourceKernel> kernel_;
  std::unique_ptr<dsp::PrintClock> print_;
  std::vector<Source> sources_;
  std::vector<std::unique_ptr<Chain>> chains_;
  RevisionTracker revisions_;
  ClipPrints clips_;
  uint64_t end_ = 0;      // the tap frame everything was read up to
  uint64_t playedTo_ = 0; // the tap frame the song last played up to
  double movedAt_ = 0.0;
  // OPT C3: the loop (ticks; none: to ≤ from), and s until what rang on has faded; where the song is; since when nothing has changed; where
  // the pass that plays began (none: not at the loop's start, or something changed since).
  double loopFrom_ = 0.0, loopTo_ = 0.0, tail_ = 0.0, tick_ = 0.0;
  uint64_t since_ = 0;
  std::optional<uint64_t> lapFrom_;
  std::optional<double> shrinkAt_;  // close(); none: open, or done
  size_t shrinkTo_ = 0;
  bool still_ = true;     // nothing comes in, and what came is printed
  bool playing_ = false;  // the newest piece
  bool told_ = false;
  std::array<float, kRead> left_{}, right_{}, partLeft_{}, partRight_{};
  std::array<float, dsp::SourceColumn::kRows> gains_{};
  std::vector<Part> parts_;
  std::thread thread_;
};

// ---- The UI thread's side ------------------------------------------------------------------------------------------------------

// VS.12: a track that is heard in a print. `body`: its edits but for those of exact EQs, by a number each has for itself. `by`: it goes
// straight in (its EQs do what they do there and then), or through another track (what they do there may last, but does not begin before
// it; that other one's `body` says the rest).
using Eqs = std::vector<std::shared_ptr<const doc::PaintEq>>;
struct VisualizerService::Heard {
  enum class By : uint8_t { Straight, Through };
  uint32_t track = 0, body = 0;
  By by = By::Straight;
  std::shared_ptr<const Eqs> eqs;  // null: none
  doc::PaintMixer mixer;           // (what it is heard in answers to its fader in its own way: right again only where that is as it was)
  // Frames that what they do may be heard before and after its place in the song, where the print has it: a lane plays in time,
  // then comes a Track Delay; and what is latent before an EQ hands it a sound the print puts back.
  double early = 0.0, late = 0.0;
};
// What was heard in what is printed at `revision` and up to the next one's.
struct VisualizerService::Past {
  uint32_t revision = 0;
  std::vector<Heard> heard;
};

// A print's state as the worker was told it, and which of its revisions may be on some column.
struct VisualizerService::Told {
  Worker::State posted;  // what the worker was last told
  uint32_t given = 0;    // the last revision something may have been printed at, up to `posted`
  // `posted` holds no longer, having held for `frames`: a column carries a revision only where all its windows see of the
  // sound was heard in one state (Worker::column), so one that held for less than a long window is on none.
  void ended(double frames, double rate) noexcept {
    if (posted.print && frames >= 0.12 * rate) given = std::max(given, posted.revision);
  }
  // Else a state that begins now takes the place of `revision`: a step of a drag was heard only while it landed.
  bool used(uint32_t revision) const noexcept { return revision <= given || (posted.print && posted.revision >= revision); }
};

struct VisualizerService::Row : Told {
  doc::TrackId track;
  uint32_t slot = engine::kNoSourceSlot;
  uint32_t revision = kLooseRevision + 1;  // what is printed next carries it
  // What its print must carry to be up to date, and which older ones are right all the same: as edits leave it, and (rights()) as it is with the
  // fader of now: what was printed too low, muted or panned away cannot be turned up to it.
  uint32_t edited = kLooseRevision + 1, current = kLooseRevision + 1;
  bool painted = false;      // only its exact EQs are others: a new revision with the next label()
  bool fed = false;          // only those of tracks it hears are: a new one with the next labelAll()
  bool beyond = true;        // VS.27: cables of other tracks have a say in what its EQs do (doc::paintEqs; not read yet: they may)
  uint32_t body = 0;         // Heard::body
  uint64_t change = 0;       // VS.54: the compile it is heard with as it is in doc_ (ProjectLink::landedUpTo)
  std::shared_ptr<const Eqs> eqs;  // its EQs as of the last label()
  doc::PaintMixer mixer;           // its fader, likewise
  std::vector<Past> past;    // of a track that hears others: since the last edit that was more; the last one: now
  std::shared_ptr<const views::StillRights> editedStill, still;
  std::shared_ptr<const views::PaintLog> paint;
  uint32_t labelled = 0;     // the revision `paint` goes up to
  bool print = true;         // no solo changes what is heard of it
  double delayMs = 0.0;      // its Track Delay
  std::shared_ptr<engine::SourceTap> tap;  // while somebody looks
  std::shared_ptr<Fresh> fresh = std::make_shared<Fresh>();
  bool again = false;        // posted must be told once more, though it is the same
  std::unique_ptr<dsp::SourceColumn> column;  // newest(): the UI's copy
  uint64_t serial = 0;
  uint64_t stale = ~uint64_t{0};  // the one that was there when the UI came back after not looking: old
};

// VS.12: a chain somebody asked for.
struct VisualizerService::Sum : Told {
  views::VisualizerChain view;
  uint32_t revision = kLooseRevision + 1;
  bool on = false;                   // it is analysed (while somebody looks)
  bool after = false;                // what leaves it is wanted too
  bool whole = true;                 // no solo changes what goes into it
  std::vector<Past> past;            // the last one: now
  std::shared_ptr<const views::StillRights> still;
  Worker::AddSum asked;              // what the worker was last told to add up, its states aside; no members: nothing
  double latest = 0.0;               // of what goes in, how late the latest is now (frames)
};

// VS.52: the chain of which only what it adds is heard.
struct VisualizerService::Added {
  doc::TrackId track;  // invalid: none (the last one fades out, or has)
  std::shared_ptr<engine::AddedSolo> solo;
  engine::AddedPlan plan;
  double reach = 0.0;  // frames: how much further back than of a sound that is heard at once its rings are read
  bool early = false;  // the plan was made with an edit on its way: once that has landed it learns anew, also when the plan stays the same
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

void VisualizerService::sync(bool reset, uint64_t change) {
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
  master_ = false;
  doc::forEachTrack(*doc_, [&](const doc::Track& t, const doc::Track* parent) {  // (the master comes last)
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
      row.body = ++bodies_;
      row.change = change != 0 ? change : link_.compilesAsked();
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
    s.still = row.still;
    s.late = link_.sourceDelay(slot) / link_.engine().config().sampleRate;
    next.push_back(std::move(row));
    list.push_back(std::move(s));
    master_ = t.kind == doc::TrackKind::Master;
  });
  bool taps = false;
  for (const Row& r : rows_)  // the tracks that are gone, before a new one gets the slot
    if (r.slot != engine::kNoSourceSlot) {
      worker_->clear(r.slot);
      taps = true;
    }
  rows_ = std::move(next);
  list_ = std::move(list);
  dirty_ = reheard_ = true;
  std::erase_if(sums_, [&](const std::unique_ptr<Sum>& s) {
    if (!reset && rowOf(s->view.track) != nullptr) return false;
    clear(*s);
    return true;
  });
  if (addedHeard().valid() && (reset || rowOf(added_->track) == nullptr)) endAdded();
  if (!looking_) return;
  sumMaster();  // (as open(): a project that was opened, a window that is there)
  for (const uint32_t i : added)
    if (listens(rows_[i])) addTap(rows_[i]);
  if (taps || !added.empty()) publishTaps();
}

VisualizerService::Row* VisualizerService::rowOf(doc::TrackId t) {
  const auto it = std::find_if(rows_.begin(), rows_.end(), [&](const Row& r) { return r.track == t; });
  return it != rows_.end() ? &*it : nullptr;
}

// ---- VS.12: the chains ----

void VisualizerService::clear(const Sum& s) {
  for (const uint32_t n : {s.view.before, s.view.gain, s.view.added}) worker_->clear(n);
}

VisualizerService::Sum* VisualizerService::sumOf(doc::TrackId t) {
  for (const auto& s : sums_)
    if (s->view.track == t) return s.get();
  const Row* r = rowOf(t);
  const doc::Track* track = t.valid() ? doc::findTrackPtr(*doc_, t) : nullptr;
  if (r == nullptr || track == nullptr || (track->kind != doc::TrackKind::Group && track->kind != doc::TrackKind::Master)) return nullptr;
  if (sums_.size() >= kMostSums) {
    // What was printed of the group that was not shown for the longest is let go of: it is printed again when it is shown and played.
    const auto it = std::find_if(sums_.begin(), sums_.end(), [](const auto& s) { return !s->on; });
    if (it == sums_.end()) return nullptr;
    clear(**it);
    sums_.erase(it);
  }
  uint32_t first = engine::kMaxSourceSlots;
  while (std::any_of(sums_.begin(), sums_.end(), [&](const auto& s) { return s->view.before == first; })) first += 3;
  if (first >= engine::kMaxSourceSlots + 3 * kMostSums || first + 2 >= opt_.store.maxSources) return nullptr;
  auto s = std::make_unique<Sum>();
  s->view.track = t;
  s->view.before = first, s->view.gain = first + 1, s->view.added = first + 2;
  s->view.after = r->slot;
  sums_.push_back(std::move(s));
  reheard_ = true;
  outdateSums();
  return sums_.back().get();
}

// One source more, while somebody looks: whoever presses Summed after playing the song has it.
void VisualizerService::sumMaster() {
  if (Sum* s = master_ ? sumOf(rows_.back().track) : nullptr; s != nullptr) s->on = true;
}

const views::VisualizerChain* VisualizerService::chain(doc::TrackId container, bool after) {
  if (stale_) sync(false);
  Sum* s = sumOf(container);
  if (s == nullptr) return nullptr;
  const bool begins = !std::exchange(s->on, true), more = after && !std::exchange(s->after, true);
  if (begins) std::rotate(std::find_if(sums_.begin(), sums_.end(), [&](const auto& x) { return x.get() == s; }), sums_.end() - 1, sums_.end());
  if (begins || more) {
    if (looking_) {
      if (master_ && listens(rows_.back()) && rows_.back().tap == nullptr) {
        addTap(rows_.back());
        publishTaps();
      }
      solo(now());
      landing_ = true;  // land() tells the worker
      worker_->remind(true);
      schedule();
    }
  }
  const Row* r = rowOf(container);
  const views::VisualizerSource& own = list_[static_cast<size_t>(r - rows_.data())];
  s->view.beforeRevision = s->revision, s->view.beforeStill = s->still;
  s->view.afterRevision = own.revision, s->view.afterStill = own.still;
  s->view.paint = own.paint;
  return &s->view;
}

void VisualizerService::shows(doc::TrackId container, bool after) {
  if (stale_) sync(false);
  const double rate = link_.engine().config().sampleRate;
  const doc::TrackId master = master_ ? rows_.back().track : doc::TrackId{};
  for (const auto& s : sums_) {
    if (s->on && s->view.track != container && s->view.track != master) {
      s->on = s->after = false;
      if (looking_) worker_->stop(s->view.before);
      s->ended(std::numeric_limits<double>::infinity(), rate), s->asked = {}, s->posted = {};
    }
    if (after || !std::exchange(s->after, false) || s->asked.after == engine::kNoSourceSlot) continue;
    if (looking_) worker_->loosen(s->view.before);
    s->asked.after = engine::kNoSourceSlot, s->asked.shift = 0, s->asked.delay = 0.0;  // (as sums() asks for a sum alone: it is not begun anew)
  }
  (void)leaveMaster();
}

// Nobody asks for what leaves the master any more: it is not tapped. True: the engine was told.
bool VisualizerService::leaveMaster() {
  if (!master_ || rows_.back().tap == nullptr || listens(rows_.back())) return false;
  rows_.back().tap = nullptr;
  publishTaps();
  worker_->stop(rows_.back().slot);
  return true;
}

bool VisualizerService::listens(const Row& r) const {
  if (!master_ || &r != &rows_.back() || addedHeard().valid()) return true;
  return std::any_of(sums_.begin(), sums_.end(), [&](const auto& s) { return s->after && s->view.track == r.track; });
}

// ---- VS.52: only what a chain adds is heard (pq/engine/added_solo.h) ----

doc::TrackId VisualizerService::addedHeard() const { return added_ != nullptr ? added_->track : doc::TrackId{}; }

void VisualizerService::hearAdded(doc::TrackId container) {
  if (stale_) sync(false);
  const doc::Track* const t = looking_ && container.valid() && rowOf(container) != nullptr ? doc::findTrackPtr(*doc_, container) : nullptr;
  if (t == nullptr || (t->kind != doc::TrackKind::Group && t->kind != doc::TrackKind::Master)) return endAdded();
  if (container == addedHeard()) return;
  const bool early = landing_ || waited_ != 0;
  if (added_ == nullptr) {
    added_ = std::make_unique<Added>();
    added_->solo = std::make_shared<engine::AddedSolo>(link_.engine().config().sampleRate, std::max(link_.config().blockFrames, 1u));
  }
  added_->track = container;
  added_->plan = {.serial = added_->plan.serial + 1};  // (there may be none yet: a group that does not play so far)
  if (master_ && rows_.back().tap == nullptr) addTap(rows_.back());  // (all that is heard goes through it)
  (void)fitTaps(early ? link_.playedDoc() : doc_);
  added_->early = early;
  if (landing_) worker_->remind(true), schedule();  // (rings that are new)
  added_->solo->hear(true);
  publishTaps();
}

void VisualizerService::endAdded() {
  if (!addedHeard().valid()) return;
  added_->track = {};
  added_->solo->hear(false);  // (it fades out; the next publishTaps() leaves it away)
}

// The rings that are too short for what is read of them now are made anew, and what is heard alone is made of the rings there are. True: the
// engine has to be told.
bool VisualizerService::fitTaps(const doc::Snapshot& plays) {
  bool other = plays != nullptr && addedHeard().valid() && planAdded(plays);
  for (Row& r : rows_) {
    if (r.tap == nullptr || holds(r) <= r.tap->ring.capacity()) continue;
    const std::shared_ptr<engine::SourceTap> was = r.tap;
    addTap(r);
    if (added_ != nullptr && added_->plan.replace(was.get(), r.tap)) ++added_->plan.serial;
    other = true;
  }
  return other;
}

bool VisualizerService::planAdded(const doc::Snapshot& plays) {
  // Who goes where is asked of the document that plays: with the newest one, a track that has just left the group would count as added
  // until the compile has landed, dry and as loud as it is.
  std::vector<std::pair<doc::TrackId, doc::TrackId>> ways;  // of every track: whose chain it goes into
  bool gone = false, there = false;
  doc::forEachTrack(*plays, [&](const doc::Track& t, const doc::Track* parent) {
    ways.emplace_back(t.id, goesTo(*plays, t, parent != nullptr ? parent->id : doc::TrackId{}));
    gone = gone || (ways.back().second.valid() && doc::findTrackPtr(*doc_, t.id) == nullptr);
    there = there || t.id == added_->track;
  });
  if (gone || !there) return false;  // (one that still plays has no ring any more; a group that does not play yet)
  engine::AddedPlan next;
  next.serial = added_->plan.serial;
  const auto goesIn = [&](doc::TrackId into, const auto& each) {
    for (const auto& [t, to] : ways)
      if (const Row* const r = to == into ? rowOf(t) : nullptr; r != nullptr && r->tap != nullptr) each(*r);
  };
  const Row& own = *rowOf(added_->track);
  const double out = link_.sourceLatency(own.slot);
  double latest = -std::numeric_limits<double>::infinity();
  goesIn(own.track, [&](const Row& r) { latest = std::max(latest, link_.sourceLatency(r.slot)); });
  // Each member's delay into the chain, and the chain's latency: as sums() has them.
  goesIn(own.track, [&](const Row& r) {
    const long frames = std::lround(latest - link_.sourceLatency(r.slot)) + std::lround(out + delayOf(own)) - std::lround(latest);
    next.members.push_back({r.tap, static_cast<uint32_t>(std::max(frames, 0L))});
  });
  next.after = own.tap;
  // Its way to the device: a bus is as late as what is in it, less the Track Delay of who made it, which its reader waits for.
  double late = -out, last = out, reach = 0.0;
  doc::TrackId at = own.track;
  while (next.through.size() < engine::AddedSolo::kMostThrough) {
    const auto w = std::find_if(ways.begin(), ways.end(), [&](const auto& x) { return x.first == at; });
    at = w != ways.end() ? w->second : doc::TrackId{};
    const Row* const r = at.valid() ? rowOf(at) : nullptr;
    if (r == nullptr || r->tap == nullptr) break;
    engine::AddedPlan::Through& through = next.through.emplace_back();
    through.after = r->tap;
    goesIn(at, [&](const Row& x) { through.before.push_back(x.tap); });
    late += delayOf(*r), last = link_.sourceLatency(r->slot);
  }
  next.late = static_cast<uint32_t>(std::max(std::lround(late + last), 0L));
  for (const engine::AddedPlan::Member& m : next.members) reach = std::max(reach, static_cast<double>(m.back));
  added_->reach = reach + next.late;  // (what is played now left the chain so long ago, and came into it before)
  if (!std::exchange(added_->early, false) && next.same(added_->plan)) return false;
  // As the group's print has it (land()): what was on its way through the chain at the last edit has left it.
  next.since = static_cast<uint64_t>(std::max(landed_ + std::max(wake(own.track.value) + out, 0.0), 0.0));
  ++next.serial;
  added_->plan = std::move(next);
  return true;
}

namespace {

using Ticks2 = std::pair<double, double>;  // from, to; from ≥ to: nowhere
constexpr double kEver = std::numeric_limits<double>::infinity();
Ticks2 both(Ticks2 a, Ticks2 b) noexcept { return !(a.first < a.second) ? b : !(b.first < b.second) ? a : Ticks2{std::min(a.first, b.first), std::max(a.second, b.second)}; }

// Where a track sounds different with the one EQs and with the other ones.
Ticks2 eqsDiffer(const Eqs* a, const Eqs* b) {
  static const Eqs kNone;  // lint-static-ok: immutable empty list, never on the audio thread
  const Eqs &x = a != nullptr ? *a : kNone, &y = b != nullptr ? *b : kNone;
  Ticks2 out{0.0, 0.0};
  const auto in = [](const Eqs& l, doc::DeviceId id) {
    const auto it = std::find_if(l.begin(), l.end(), [&](const auto& e) { return e->id == id; });
    return it != l.end() ? it->get() : nullptr;
  };
  const auto alone = [&](const doc::PaintEq& e) {  // the other one has none like it: as if it were switched off there
    doc::PaintEq off = e;
    off.active = false;
    out = both(out, views::paintDiffers(e, off));
  };
  for (const auto& e : x)
    if (const doc::PaintEq* o = in(y, e->id); o == nullptr) alone(*e);
    else if (o != e.get() && !(*o == *e)) out = both(out, views::paintDiffers(*e, *o));
  for (const auto& e : y)
    if (in(x, e->id) == nullptr) alone(*e);
  return out;
}

}  // namespace

std::shared_ptr<const views::StillRights> VisualizerService::renew(std::vector<Past>& past, uint32_t revision, std::vector<Heard> now, uint32_t oldest) const {
  auto still = std::make_shared<views::StillRights>();
  // A window hears a little of what is beside its column.
  constexpr double kBeside = 16.0 * static_cast<double>(dsp::PrintStore::kColumnTicks);
  const TempoMap& tempo = doc_->timeline->tempoMap;
  const double rate = link_.engine().config().sampleRate;
  const auto moved = [&](double tick, double frames) {
    if (frames == 0.0 || !std::isfinite(tick)) return tick;
    return tempo.secondsToTicks(tempo.ticksToSeconds(static_cast<Ticks>(std::max(tick, 0.0))) + frames / rate);
  };
  for (size_t p = 0; p < past.size(); ++p) {
    const uint32_t until = p + 1 < past.size() ? past[p + 1].revision : revision;
    if (until <= oldest) continue;
    const std::vector<Heard>& was = past[p].heard;
    Ticks2 other{0.0, 0.0};
    if (!std::equal(was.begin(), was.end(), now.begin(), now.end(), [](const Heard& a, const Heard& b) { return a.track == b.track && a.body == b.body && a.by == b.by; })) continue;
    for (size_t i = 0; i < now.size(); ++i) {
      if (!(was[i].mixer == now[i].mixer)) {
        other = {-kEver, kEver};
        break;
      }
      if (was[i].eqs == now[i].eqs) continue;
      const Ticks2 here = eqsDiffer(was[i].eqs.get(), now[i].eqs.get());
      if (here.first < here.second) other = both(other, {moved(here.first, -now[i].early) - kBeside, now[i].by == Heard::By::Through ? kEver : moved(here.second, now[i].late) + kBeside});
    }
    if (other.first == -kEver && other.second == kEver) continue;
    still->push_back({std::max(past[p].revision, oldest), until, other.first, other.second});
  }
  if (past.size() == kMostPasts) past.erase(past.begin());
  past.push_back({revision, std::move(now)});
  return still->empty() ? nullptr : still;
}

double VisualizerService::delayOf(const Row& r) const {
  return link_.sourceDelay(r.slot);
}

VisualizerService::Heard VisualizerService::heardFrom(const Row& r) const {
  const double latency = link_.sourceLatency(r.slot);  // (what is latent, less the delay: tracks played by one unit share one)
  return {r.track.value, 0, Heard::By::Through, r.eqs, r.mixer, std::max(latency, 0.0), std::max({delayOf(r), -latency, 0.0})};
}

std::vector<const VisualizerService::Row*> VisualizerService::rowsIn(uint32_t track) const {
  std::vector<uint32_t> found{track};
  for (size_t k = 0; k < found.size(); ++k)
    for (const auto& [from, to] : edges_)
      if (to == found[k] && std::find(found.begin(), found.end(), from) == found.end()) found.push_back(from);
  std::sort(found.begin() + 1, found.end());
  std::vector<const Row*> out;
  for (const uint32_t id : found)
    if (const auto r = std::find_if(rows_.begin(), rows_.end(), [&](const Row& x) { return x.track.value == id; }); r != rows_.end()) out.push_back(&*r);
  return out;
}

void VisualizerService::heardIn(uint32_t track, std::vector<Heard>& out) const {
  const std::vector<const Row*> in = rowsIn(track);
  double ahead = 0.0;  // (those it is heard through may have a Track Delay that is before the beat too)
  for (const Row* r : in) ahead += std::max(-delayOf(*r), 0.0);
  for (const Row* r : in) {
    if (r->track.value == track) continue;
    out.push_back(heardFrom(*r));
    out.back().early += ahead - std::max(-delayOf(*r), 0.0);
  }
}

// What was heard before an edit is still on its way for that long after it, through what is latent and through Track Delays: until
// when it is in `track`, in frames of the song (its bus: as many as its own latency later).
double VisualizerService::wake(uint32_t track) const {
  const std::vector<const Row*> in = rowsIn(track);
  double behind = 0.0, most = -std::numeric_limits<double>::infinity();
  for (const Row* r : in) behind += std::max(delayOf(*r), 0.0);
  for (const Row* r : in) {
    const double latency = link_.sourceLatency(r->slot), delay = delayOf(*r);
    most = std::max(most, std::max(latency + delay, 0.0) - latency + behind - std::max(delay, 0.0));
  }
  return most;
}

void VisualizerService::outdateSums() {
  if (!std::exchange(reheard_, false)) return;
  for (const auto& s : sums_) {
    std::vector<Heard> now;
    s->view.members.clear();
    doc::forEachTrack(*doc_, [&](const doc::Track& t, const doc::Track* parent) {
      if (goesTo(*doc_, t, parent != nullptr ? parent->id : doc::TrackId{}) != s->view.track) return;
      const Row* r = rowOf(t.id);
      if (r == nullptr) return;
      s->view.members.push_back(r->slot);
      now.push_back(heardFrom(*r));
      now.back().body = r->body, now.back().by = Heard::By::Straight;
      heardIn(t.id.value, now);
    });
    const auto same = [](const Heard& a, const Heard& b) {
      if (a.track != b.track || a.body != b.body || a.by != b.by || !(a.mixer == b.mixer)) return false;
      const Ticks2 other = a.eqs == b.eqs ? Ticks2{} : eqsDiffer(a.eqs.get(), b.eqs.get());
      return !(other.first < other.second);
    };
    if (!s->past.empty()) {
      const std::vector<Heard>& was = s->past.back().heard;
      if (std::equal(was.begin(), was.end(), now.begin(), now.end(), same)) continue;
      // Nothing was printed at the last one yet (a step of a drag): this one takes its place.
      if (!s->used(s->past.back().revision)) s->past.pop_back();
      else ++s->revision;
    }
    s->still = renew(s->past, s->revision, std::move(now), 0);
    s->view.beforeRevision = s->revision, s->view.beforeStill = s->still;
    dirty_ = landing_ = true;
  }
}

void VisualizerService::labelAll() {
  for (size_t i = 0; i < rows_.size(); ++i) {
    Row& r = rows_[i];
    if (r.fed && !r.painted && r.used(r.revision)) ++r.revision;
    label(i);
  }
  if (!reheard_) return;
  for (size_t i = 0; i < rows_.size(); ++i) {
    Row& r = rows_[i];
    const bool fed = std::exchange(r.fed, false);
    if (!fed && !r.past.empty()) continue;
    std::vector<Heard> now;
    heardIn(r.track.value, now);
    if (now.empty() && !fed) continue;  // (it hears nobody)
    if (fed && !r.past.empty() && !r.used(r.past.back().revision)) r.past.pop_back();
    if (fed) r.edited = r.revision, dirty_ = true;
    r.editedStill = renew(r.past, r.revision, std::move(now), r.paint != nullptr ? r.paint->front().revision : 0);
    rights(i);
  }
}

// VS.34: of what is right since the edits, what can be made the sound of the fader of now.
void VisualizerService::rights(size_t row) {
  Row& r = rows_[row];
  r.current = r.edited, r.still = r.editedStill;
  if (r.paint != nullptr && std::any_of(r.paint->begin(), r.paint->end(), [&](const views::PaintState& s) { return !s.mixer.tells(r.mixer); })) {
    constexpr uint32_t kNow = UINT32_MAX;  // (`until` of the last one: what is printed from now on, too)
    auto still = std::make_shared<views::StillRights>();
    const auto put = [&](const views::StillRight& s) {
      if (!still->empty() && still->back().until == s.since && still->back().from == s.from && still->back().to == s.to) still->back().until = s.until;
      else still->push_back(s);
    };
    const auto of = [&](const views::StillRight& s) {
      for (size_t k = 0; k < r.paint->size(); ++k) {
        const uint32_t since = std::max(s.since, (*r.paint)[k].revision), until = std::min(s.until, k + 1 < r.paint->size() ? (*r.paint)[k + 1].revision : kNow);
        if (since < until && (*r.paint)[k].mixer.tells(r.mixer)) put({since, until, s.from, s.to});
      }
    };
    if (r.still != nullptr) std::for_each(r.still->begin(), r.still->end(), of);
    of({r.current, kNow, 0.0, 0.0});
    r.current = still->empty() ? r.revision : still->back().since;  // (the last state is that of now)
    if (!still->empty()) still->pop_back();
    r.still = still->empty() ? nullptr : std::move(still);
  }
  list_[row].revision = r.current, list_[row].still = r.still;
}

void VisualizerService::sums() {
  for (const auto& s : sums_) {
    if (!s->on) continue;
    Worker::AddSum next;
    next.slot = s->view.before, next.gain = s->view.gain, next.added = s->view.added;
    double latest = s->view.members.empty() ? 0.0 : link_.sourceLatency(s->view.members.front());
    for (const uint32_t slot : s->view.members) latest = std::max(latest, link_.sourceLatency(slot));
    for (const uint32_t slot : s->view.members) {
      const auto r = std::find_if(rows_.begin(), rows_.end(), [&](const Row& x) { return x.slot == slot; });
      if (r != rows_.end() && r->tap != nullptr) next.members.push_back({slot, std::lround(latest - link_.sourceLatency(slot)), r->tap});
    }
    Row* own = rowOf(s->view.track);
    if (s->after && own->tap != nullptr) {
      next.after = own->slot, next.delay = delayOf(*own);
      next.shift = std::lround(link_.sourceLatency(own->slot) + next.delay) - std::lround(latest);  // (as far apart as the taps have them)
    }
    s->latest = latest;  // (posted.latency is what the worker was told: land() compares)
    if (next.members == s->asked.members && next.after == s->asked.after && next.shift == s->asked.shift && next.delay == s->asked.delay) continue;
    next.state = {0.0, s->revision, false, latest, s->revision};  // (land() says from when on it is printed)
    next.afterState = own->posted;
    next.afterState.print = false;
    s->ended(std::numeric_limits<double>::infinity(), link_.engine().config().sampleRate);
    s->posted = next.state;
    s->asked = next;
    worker_->add(std::move(next));
    retell_ = true;
    own->again = true;  // its state once more: the two prints that follow it are new
  }
}

double VisualizerService::holds(const Row& r) const {
  // Room for the UI thread to be late, for a track that is read later (Worker::advance), and for a sum that waits for a later one.
  const double rate = link_.engine().config().sampleRate, own = link_.sourceLatency(r.slot);
  double latest = own;
  for (const Row& x : rows_) latest = std::max(latest, link_.sourceLatency(x.slot));
  const double alone = addedHeard().valid() && added_->plan.uses(r.tap.get()) ? added_->reach : 0.0;  // VS.52
  return kRingSeconds * rate + std::max({std::max(0.0, r.delayMs) * 1e-3 * rate, latest - own, alone});
}

void VisualizerService::addTap(Row& r) {
  const double rate = link_.engine().config().sampleRate;
  const uint32_t block = link_.config().blockFrames;
  const double hold = holds(r);
  const uint32_t capacity = std::bit_ceil(std::max(static_cast<uint32_t>(hold), 4 * std::max(block, kRead)));
  r.tap = std::make_shared<engine::SourceTap>(capacity, std::max(block, 1u));
  r.ended(std::numeric_limits<double>::infinity(), rate);
  r.posted = {0.0, r.revision, false, link_.sourceLatency(r.slot), r.current};  // nothing is printed until land() says what plays
  worker_->add({r.slot, r.tap, r.fresh, r.posted});
  retell_ = true;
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
  for (const Row& r : rows_)
    if (r.tap != nullptr) set->taps.push_back({r.slot, r.tap});
  if (added_ != nullptr && (added_->track.valid() || !added_->solo->gone())) set->solo = added_->solo, set->added = added_->plan;
  program->setSourceTaps(std::move(set));
}

void VisualizerService::open() {
  clock_ = std::make_shared<engine::SourceClock>();
  landed_ = 0.0;
  retell_ = true;
  repeatsAt_.reset();
  worker_->open(clock_, link_.engine().config().sampleRate);
  sumMaster();
  for (const auto& s : sums_) s->ended(std::numeric_limits<double>::infinity(), link_.engine().config().sampleRate), s->asked = {}, s->posted = {};
  for (Row& r : rows_)
    if (listens(r)) addTap(r);
  solo(0);
  const std::span<const doc::ParamRef> held = link_.overriddenAutomation();
  if (!std::equal(held.begin(), held.end(), overridden_.begin(), overridden_.end())) {  // (while nobody looked)
    overridden_.assign(held.begin(), held.end());
    for (Row& r : rows_) r.painted = true;  // (label() finds out which are the same)
  }
  publishTaps();
  ask(0);  // (whatever was edited meanwhile)
  askedDoc_ = asked_;
  landing_ = true;
  worker_->remind(true);
}

void VisualizerService::close() {
  looking_ = false;
  if (addedHeard().valid()) dirty_ = true;  // (it ends: whoever shows it, a tab that comes back, is told)
  added_ = nullptr;
  publishTaps();
  worker_->remind(false);
  worker_->close(opt_.closedSeconds, opt_.parkedBytes);
  for (Row& r : rows_) r.tap = nullptr, r.beyond = true;  // (the edits from here on are not read)
  for (const auto& s : sums_) s->ended(std::numeric_limits<double>::infinity(), link_.engine().config().sampleRate), s->asked = {}, s->posted = {};
  clock_ = nullptr;
  landing_ = false;
  waited_ = 0;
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

void VisualizerService::park() {
  look(false);
  worker_->shrink(opt_.parkedBytes);
}

std::span<const views::VisualizerSource> VisualizerService::sources() {
  if (stale_) sync(false);
  return std::span<const views::VisualizerSource>(list_).first(list_.size() - (master_ ? 1 : 0));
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
  reheard_ = true;
  const uint64_t compiles = link_.compilesAsked();
  if (reset || e.changes.structural()) sync(reset, compiles + 1);  // (such an edit asks for one, once this has returned)
  else if (e.changes.has(doc::kChangeMeta) || e.changes.has(doc::kChangeParam) || e.changes.has(doc::kChangeAutomation))
    stale_ = dirty_ = true;  // a name, a colour, a Track Delay, a send (does a return sound?): sync() when somebody asks
  if (!looking_) return;
  solo(frame);
  if (!reset) painted(*e.before, frame);
  ask(compiles);
  askedDoc_ = asked_;
  landing_ = true;
  editedAt_ = seconds();
  worker_->remind(true);
  schedule();
}

void VisualizerService::onEngine() {
  if (!looking_) return;
  if (std::exchange(added_, nullptr) != nullptr) dirty_ = true;  // (another rate, other rings)
  open();
  pump();
}

void VisualizerService::solo(uint64_t frame) {
  const std::vector<uint32_t> altered = tracksChangedBySolo(*doc_, link_.listening());
  for (const auto& s : sums_) {
    s->whole = std::none_of(s->view.members.begin(), s->view.members.end(), [&](uint32_t slot) {
      const auto r = std::find_if(rows_.begin(), rows_.end(), [&](const Row& x) { return x.slot == slot; });
      return r != rows_.end() && std::binary_search(altered.begin(), altered.end(), r->track.value);
    });
    if (s->whole || !s->posted.print) continue;
    s->ended(static_cast<double>(frame) - s->posted.from, link_.engine().config().sampleRate);
    s->posted.from = static_cast<double>(frame), s->posted.print = false;
    worker_->state(s->view.before, s->posted);
  }
  for (Row& r : rows_) {
    r.print = !std::binary_search(altered.begin(), altered.end(), r.track.value);
    if (master_ && &r == &rows_.back()) r.print = altered.empty();  // (it hears them all, and is no track of that list)
    if (r.print || !r.posted.print) continue;
    r.ended(static_cast<double>(frame) - r.posted.from, link_.engine().config().sampleRate);
    r.posted.from = static_cast<double>(frame);
    r.posted.print = false;
    worker_->state(r.slot, r.posted);
  }
}

namespace {
// The oldest revision of which something is still right, if `revision` is the one that is up to date.
uint32_t oldestRight(const std::shared_ptr<const views::StillRights>& still, uint32_t revision) noexcept { return still != nullptr ? still->front().since : revision; }
}  // namespace

void VisualizerService::painted(const doc::Project& before, uint64_t frame) {
  const std::span<const doc::ParamRef> held = link_.overriddenAutomation();
  const bool hands = !std::equal(held.begin(), held.end(), overridden_.begin(), overridden_.end());
  const doc::MovedCables cables(before, *doc_);  // (VS.27: a depth or a stroke moves cables of one track; the EQs of the others are not read)
  const auto loosely = [&](Row& r) {
    if (!r.posted.print || r.posted.revision == kLooseRevision) return;
    r.ended(static_cast<double>(frame) - r.posted.from, link_.engine().config().sampleRate);
    r.posted.from = static_cast<double>(frame);
    r.posted.revision = kLooseRevision;
    r.posted.current = oldestRight(r.still, r.current);
    worker_->state(r.slot, r.posted);
  };
  std::vector<uint32_t> moved;  // the tracks
  bool byHand = false;
  for (Row& r : rows_) {
    const doc::Track *a = doc::findTrackPtr(before, r.track), *b = doc::findTrackPtr(*doc_, r.track);
    if (a == nullptr || b == nullptr || (a == b && !hands && !cables.at(*b, r.beyond))) continue;
    const std::shared_ptr<const doc::TrackEqs> old = link_.trackEqs(before, r.track), now = link_.trackEqs(*doc_, r.track);
    r.beyond = now->beyond;
    const doc::PaintMixer fader = doc::paintMixer(*doc_, r.track, held);
    bool same = false;
    if (hands) {
      // What an override changes is no difference of the documents.
      std::vector<doc::PaintEq> was = old->eqs, then = now->eqs, is = now->eqs;
      doc::playKnobs(then, overridden_), doc::playKnobs(was, overridden_), doc::playKnobs(is, held);
      if (!(then == is) || !(doc::paintMixer(*doc_, r.track, overridden_) == fader)) r.painted = landing_ = byHand = true;
      same = was == is;
    } else {
      same = old->eqs == now->eqs;
    }
    if (same && doc::paintMixer(before, r.track, overridden_) == fader) continue;
    moved.push_back(r.track.value);
    loosely(r);
  }
  overridden_.assign(held.begin(), held.end());
  if (moved.empty()) return;
  // What such a track is heard in is as loose.
  for (size_t k = 0; k < moved.size(); ++k)
    for (const auto& [from, to] : edges_)
      if (from == moved[k] && std::find(moved.begin(), moved.end(), to) == moved.end()) moved.push_back(to);
  const auto in = [&](uint32_t t) { return std::find(moved.begin(), moved.end(), t) != moved.end(); };
  for (Row& r : rows_) {
    if (!in(r.track.value)) continue;
    loosely(r);
    if (byHand && !r.past.empty()) r.fed = reheard_ = true;  // (no document says so)
  }
  for (const auto& s : sums_) {
    if (!s->posted.print || s->posted.revision == kLooseRevision || s->past.empty()) continue;
    const std::vector<Heard>& heard = s->past.back().heard;
    if (std::none_of(heard.begin(), heard.end(), [&](const Heard& h) { return in(h.track); })) continue;
    s->ended(static_cast<double>(frame) - s->posted.from, link_.engine().config().sampleRate);
    s->posted.from = static_cast<double>(frame), s->posted.revision = kLooseRevision, s->posted.current = oldestRight(s->still, s->revision);
    worker_->state(s->view.before, s->posted);
  }
}

void VisualizerService::label(size_t row) {
  Row& r = rows_[row];
  if (std::exchange(r.painted, false)) ++r.revision;
  if (r.labelled == r.revision) return;
  r.labelled = r.revision;
  const std::shared_ptr<const doc::TrackEqs> read = link_.trackEqs(*doc_, r.track);
  std::vector<doc::PaintEq> played;  // … by the knobs that are overridden
  if (!overridden_.empty()) played = read->eqs, doc::playKnobs(played, overridden_);
  const std::vector<doc::PaintEq>& now = overridden_.empty() ? read->eqs : played;
  // A state nothing was printed at (a step of a drag: only loosely until land()) says nothing about any column. This one takes
  // its place, else a drag of a few seconds would push out every state the song was printed at.
  const bool unused = r.paint != nullptr && !r.used(r.paint->back().revision);
  const size_t states = r.paint != nullptr ? r.paint->size() - (unused ? 1 : 0) : 0;
  const std::vector<std::shared_ptr<const doc::PaintEq>>* last = states > 0 ? &(*r.paint)[states - 1].eqs : nullptr;
  std::vector<std::shared_ptr<const doc::PaintEq>> eqs;
  r.mixer = doc::paintMixer(*doc_, r.track, overridden_);
  bool same = last != nullptr && last->size() == now.size() && (*r.paint)[states - 1].mixer == r.mixer;
  for (const doc::PaintEq& e : now) {
    std::shared_ptr<const doc::PaintEq> kept;
    if (last != nullptr)
      for (const auto& x : *last)
        if (x->id == e.id && *x == e) kept = x;
    if (kept == nullptr) kept = std::make_shared<const doc::PaintEq>(e);
    same = same && kept == (*last)[eqs.size()];
    eqs.push_back(std::move(kept));
  }
  if (!same || unused) {
    auto log = std::make_shared<views::PaintLog>();
    if (states > 0) log->assign(r.paint->begin(), r.paint->begin() + static_cast<std::ptrdiff_t>(states));
    if (!same && log->size() == kPaintStates) {
      log->erase(log->begin());
      r.edited = std::max(r.edited, log->front().revision);
      r.editedStill = nullptr;
    }
    r.eqs = std::make_shared<const Eqs>(eqs);  // (also when it is what it was before the one that goes: an undo)
    reheard_ = true;
    if (!same) log->push_back({r.revision, std::move(eqs), r.mixer});
    r.paint = std::move(log);
  }
  rights(row);
  list_[row].paint = r.paint;
  dirty_ = true;
}

void VisualizerService::pluginMoves(doc::DeviceId device, uint64_t change) {
  for (const Moved& m : moved_)
    if (m.device == device) change = std::max(change, m.change);  // (made, and turned before it was heard)
  std::erase_if(moved_, [&](const Moved& m) { return m.device == device; });
  moved_.push_back({device, change});
}

void VisualizerService::onPlugins(std::span<const doc::DeviceId> devices) {
  for (const doc::DeviceId d : devices) pluginMoves(d, 0);
  if (!looking_) return;
  ask(link_.compilesAsked());
  landing_ = true;
  worker_->remind(true);
}

void VisualizerService::onPluginMade(doc::DeviceId device) {
  if (tracksOf({device}).empty()) return;  // (nobody hears it: nothing is outdated)
  pluginMoves(device, link_.compilesAsked());
  if (!looking_) return;
  ask(link_.compilesAsked());
  landing_ = true;
  worker_->remind(true);
}

void VisualizerService::ask(uint64_t since) {
  std::vector<doc::DeviceId> plugins;
  open_.push_back({++asked_, since});
  worker_->stir();
  repeatsAt_.reset();
  for (Moved& m : moved_)
    if (m.asked == 0) m.asked = asked_, plugins.push_back(m.device);
  // The first one is compared with what plays: that says whom the edits on their way are for, but for the tracks they add.
  doc::Snapshot from = answered_ == 0 ? link_.playedDoc() : nullptr;
  if (answered_ == 0)
    for (Row& r : rows_) r.change = from != nullptr && doc::findTrackPtr(*from, r.track) != nullptr ? 0 : std::max(r.change, link_.compilesAsked());
  worker_->compare(doc_, std::move(plugins), asked_, std::move(from));
}

std::vector<uint32_t> VisualizerService::tracksOf(std::vector<doc::DeviceId> devices) const {
  const auto by = [](doc::DeviceId a, doc::DeviceId b) { return a.value < b.value; };
  std::sort(devices.begin(), devices.end(), by);
  std::vector<uint32_t> out, off;  // off: the tracks that are, or stand in a group that is
  doc::forEachTrack(*doc_, [&](const doc::Track& t, const doc::Track* parent) {
    if (!t.active || (parent != nullptr && std::find(off.begin(), off.end(), parent->id.value) != off.end())) {
      off.push_back(t.id.value);
      return;
    }
    const auto plays = [&](const doc::Device* d) {
      for (uint32_t depth = 0; d->active && d->group.valid() && depth < doc::kMaxGroupDepth; ++depth) {
        const auto at = std::find_if(t.devices.begin(), t.devices.end(), [&](const doc::DevicePtr& x) { return x->id == d->group; });
        if (at == t.devices.end()) break;
        d = at->get();
      }
      return d->active;
    };
    if (std::any_of(t.devices.begin(), t.devices.end(), [&](const doc::DevicePtr& d) { return std::binary_search(devices.begin(), devices.end(), d->id, by) && plays(d.get()); }))
      out.push_back(t.id.value);
  });
  return out;
}

bool VisualizerService::lookBehind(uint64_t landed) {
  std::erase_if(moved_, [&](const Moved& m) { return m.asked != 0 && m.asked <= answered_ && m.change <= landed; });
  std::vector<doc::DeviceId> plugins = link_.pendingPlugins();
  for (const Moved& m : moved_) plugins.push_back(m.device);
  if (behind_.of == doc_ && behind_.answered == answered_ && behind_.plugins == plugins) return false;  // (else a walk over all devices)
  std::vector<uint32_t> tracks = plugins.empty() ? std::vector<uint32_t>{} : tracksOf(plugins);
  for (size_t k = 0; k < tracks.size(); ++k)  // … and all they are heard in
    for (const auto& [from, to] : edges_)
      if (from == tracks[k] && std::find(tracks.begin(), tracks.end(), to) == tracks.end()) tracks.push_back(to);
  std::sort(tracks.begin(), tracks.end());
  const bool others = tracks != behind_.tracks;
  behind_ = {std::move(tracks), doc_, answered_, std::move(plugins)};
  return others;
}

void VisualizerService::land() {
  if (link_.editGrowing()) return;  // VS.49 (its prints stay loose until it is whole)
  // (A document that is not compared yet may say of any track that it waits; what a plugin outdates is known to lookBehind().)
  if ((!landing_ && waited_ == 0) || answered_ < askedDoc_) return;
  const uint64_t landed = link_.landedUpTo();
  if (landed == 0) return;
  if (lookBehind(landed) || landed != waited_) landing_ = true;
  if (!landing_) return;
  // Asleep, the engine has taken everything and every glide has ended, once the edit's own wake is over; the next block
  // is the first one of what is heard next.
  const bool asleep = link_.engine().asleep();
  if (asleep && seconds() - editedAt_ < 0.1) return;
  if (stale_) sync(false);
  const double rate = link_.engine().config().sampleRate;
  const double from = landed_ = static_cast<double>(now()) + (asleep ? 0.0 : kSettleSeconds * rate);
  const auto compiles = [&](const Row& r) { return std::min(r.change, link_.compilesAsked()) > landed; };  // (min: it asked for none after all)
  const auto waits = [&](const Row& r) { return compiles(r) || std::binary_search(behind_.tracks.begin(), behind_.tracks.end(), r.track.value); };
  // VS.52: what is heard alone stays as it is while it waits. (playedDoc() is behind once an image that was held is there, until the next compile.)
  const Row* const heard = addedHeard().valid() ? rowOf(added_->track) : nullptr;
  if (fitTaps(heard == nullptr || waits(*heard) ? nullptr : landed == link_.compilesAsked() ? doc_ : link_.playedDoc())) publishTaps();
  bool all = true;  // (those that wait go on as the worker was told last)
  labelAll();  // (a row that sync() added)
  outdateSums();
  sums();
  const bool level = asleep || std::all_of(rows_.begin(), rows_.end(), [&](const Row& r) { return link_.sourceLatency(r.slot) == 0.0; });
  for (const auto& s : sums_) {
    if (!s->on) continue;
    double after = 0.0;
    const Row* const own = rowOf(s->view.track);
    bool whole = own == nullptr || !compiles(*own);  // (who goes into it)
    for (const Row& r : rows_) {
      if (std::find(s->view.members.begin(), s->view.members.end(), r.slot) == s->view.members.end()) continue;
      whole = whole && !waits(r);
      if (!level) after = std::max(after, wake(r.track.value) + s->latest);
    }
    all = all && whole;
    if (!whole) continue;
    const Worker::State next{from + after, s->revision, s->whole, s->latest, oldestRight(s->still, s->revision)};
    if (next.sameAs(s->posted)) continue;
    s->ended(std::numeric_limits<double>::infinity(), rate);
    s->posted = next;
    worker_->state(s->view.before, next);
  }
  for (Row& r : rows_) {
    if (waits(r)) {
      all = false;
      continue;
    }
    const Worker::State next{level ? from : from + std::max(wake(r.track.value) + link_.sourceLatency(r.slot), 0.0), r.revision, r.print, link_.sourceLatency(r.slot), oldestRight(r.still, r.current)};
    if (next.sameAs(r.posted) && !std::exchange(r.again, false)) continue;
    r.ended(std::numeric_limits<double>::infinity(), rate);
    r.posted = next;
    worker_->state(r.slot, next);
  }
  landing_ = false;
  waited_ = all ? 0 : landed;
  if (all) worker_->remind(false);
}

void VisualizerService::clipsMoved(std::vector<ClipStep> clips) {
  if (clips.empty()) return;
  const double perSample = 1.0 / link_.engine().config().sampleRate;
  std::vector<Worker::Moved> all;
  for (ClipStep& c : clips) {
    const Row* const own = rowOf(doc::TrackId{c.track});
    if (own == nullptr) continue;
    // (A Track Delay moves the track's own print, and with it what it is heard in.)
    const double perSecond = doc_->timeline->tempoMap.bpmAt(c.from) / 60.0 * static_cast<double>(kPpq);
    const auto late = [&](const Row* r) { return r != nullptr ? link_.sourceDelay(r->slot) * perSample * perSecond : 0.0; };
    const double fed = c.clipTrack != c.track ? late(rowOf(doc::TrackId{c.clipTrack})) : 0.0;
    Worker::Moved m;
    for (const uint32_t t : c.others)
      if (const Row* const r = rowOf(doc::TrackId{t}); r != nullptr) m.others.push_back(r->slot);
    c.others.clear();
    m.step = std::move(c);
    const auto to = [&](uint32_t slot, uint32_t revision, double ticks) {
      m.slot = slot, m.revision = revision, m.late = static_cast<Ticks>(std::lround(ticks));
      all.push_back(m);
    };
    to(own->slot, own->revision, fed + late(own));
    for (const auto& s : sums_) {
      if (s->view.track != own->track) continue;
      to(s->view.before, s->revision, fed);
      for (const uint32_t n : {s->view.gain, s->view.added}) to(n, own->revision, fed);
    }
  }
  if (!all.empty()) worker_->clips(std::move(all));
}

// Who does is what auto-flatten goes by (ProjectLink::readTrackAwake, graph::songPosition): what is not proven to depend on the song's
// position alone is analysed in every pass, as before. So is what somebody may play or try notes on (armed, monitored, on screen), what
// goes through an impulse response (nobody says how long it rings), and what no such proof is made for: groups, returns, the master.
void VisualizerService::repeats() {
  const views::TransportLoop loop = link_.loop();
  const Ticks from = loop.enabled ? loop.start : 0, to = loop.enabled ? loop.end : 0;
  const bool other = from != repeatFrom_ || to != repeatTo_;
  const uint64_t frame = now();
  std::vector<Repeat> who = repeats_;
  if (to <= from) {
    who.clear();
  } else if (other || retell_ || !repeatsAt_ || (frame > *repeatsAt_ && static_cast<double>(frame - *repeatsAt_) >= link_.engine().config().sampleRate)) {
    constexpr uint32_t kPlayed = kSongReasons | bit(StayLive::Armed) | bit(StayLive::Monitored) | bit(StayLive::Shown);
    const std::span<const ProjectLink::TrackAwake> awake = link_.readTrackAwake();
    if (!awake.empty()) {  // (else a compile: at the next turn)
      repeatsAt_ = frame;
      who.clear();
      for (const ProjectLink::TrackAwake& a : awake)
        if (const Row* const r = rowOf(a.track); r != nullptr && (a.why & kPlayed) == 0 && !a.convolves) who.push_back({r->slot, a.settle});
      for (const auto& s : sums_) {  // a sum does if all that goes into it does
        double settle = 0.0;
        const bool all = std::all_of(s->view.members.begin(), s->view.members.end(), [&](uint32_t slot) {
          const auto it = std::find_if(who.begin(), who.end(), [&](const Repeat& x) { return x.slot == slot; });
          if (it != who.end()) settle = std::max(settle, it->settle);
          return it != who.end();
        });
        if (all && !s->view.members.empty()) who.push_back({s->view.before, settle});
      }
    }
  }
  if (!other && !std::exchange(retell_, false) && who == repeats_) return;
  repeatFrom_ = from, repeatTo_ = to, repeats_ = who;
  worker_->repeats(std::move(who), from, to, opt_.tailSeconds);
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
      for (views::VisualizerSource& s : list_)
        if (const double late = link_.sourceDelay(s.source) / link_.engine().config().sampleRate; std::exchange(s.late, late) != late) dirty_ = true;
    }
    std::vector<ClipStep> clips;
    if (Worker::Answer now; worker_->compared(answered_, now)) {
      // Whom it names waits for the last compile that was asked for by what it is about; none: that plays at once.
      const uint64_t since = open_.front().since;
      std::erase_if(open_, [&](const Asked& a) { return a.serial <= answered_; });
      const uint64_t change = open_.empty() ? link_.compilesAsked() : open_.front().since;
      landing_ = true;
      edges_ = std::move(now.edges);
      clips = std::move(now.clips);
      reheard_ = true;
      for (size_t i = 0; i < rows_.size(); ++i) {
        Row& r = rows_[i];
        const auto in = [&](const std::vector<uint32_t>& v) { return std::find(v.begin(), v.end(), r.track.value) != v.end(); };
        r.painted = r.painted || in(now.painted);
        r.fed = r.fed || in(now.fed);
        if (change > since && (in(now.painted) || in(now.fed) || in(now.tracks))) r.change = change;
        if (!in(now.tracks)) continue;
        r.edited = ++r.revision;
        r.body = ++bodies_;
        r.past.clear();
        r.editedStill = nullptr;
        rights(i);
        dirty_ = true;
      }
    }
    if (answered_ >= askedDoc_) labelAll();
    outdateSums();
    clipsMoved(std::move(clips));  // (now all revisions are those of the song as it is)
    land();
    if (added_ != nullptr && !added_->track.valid() && added_->solo->gone()) {  // VS.52: it has faded out: as if it had not been
      added_ = nullptr;
      if (!leaveMaster()) publishTaps();
    }
    repeats();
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
