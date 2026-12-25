#include "pq/document/store.h"

#include <algorithm>
#include <atomic>
#include <unordered_map>
#include <utility>

#include "pq/document/circuit_places.h"
#include "pq/document/history.h"

namespace pq::doc {

// ---- History ---------------------------------------------------------------------------------------------------

void History::push(Entry e) {
  entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(cursor_), entries_.end());
  entries_.push_back(std::move(e));
  cursor_ = entries_.size();
}

const History::Entry* History::place(Entry& e, bool forward, uint64_t at, std::shared_ptr<const CircuitPlaces>& homes) {
  e.at = at;
  if (e.homes != homes) {
    CircuitPlacesPtr there = homesAgain(e.homes, homes, forward ? *e.after : *e.before);
    e.homes = std::exchange(homes, std::move(there));
  }
  return &e;
}

void History::amendLast(Snapshot after, const ChangeSet& more) {
  if (entries_.empty() || cursor_ != entries_.size()) return;
  Entry& e = entries_.back();
  e.after = std::move(after);
  e.changes.merge(more);
  e.changes.normalize();
}

void History::remap(const std::function<Snapshot(const Snapshot&)>& f) {
  for (Entry& e : entries_) {
    e.before = f(e.before);
    e.after = f(e.after);
  }
}

void History::clear() noexcept {
  entries_.clear();
  cursor_ = 0;
}

// ---- DocumentStore ---------------------------------------------------------------------------------------------

uint64_t DocumentStore::nextSerial() noexcept {
  static std::atomic<uint64_t> last{0};  // (stores are made on any thread)
  return last.fetch_add(1, std::memory_order_relaxed) + 1;
}

DocumentStore::DocumentStore() : current_(makeDefaultProject(ids_)) {}

DocumentStore::DocumentStore(Snapshot initial) : current_(std::move(initial)) {
  ids_.reserveThrough(maxEntityId(*current_));
}

namespace {

struct Flag {  // set for a scope, whatever leaves it
  bool& flag;
  bool was;
  explicit Flag(bool& f) noexcept : flag(f), was(std::exchange(f, true)) {}
  ~Flag() { flag = was; }
  Flag(const Flag&) = delete;
  Flag& operator=(const Flag&) = delete;
};

}  // namespace

void DocumentStore::settle() {
  if (inGesture() || !waiting()) return;
  const Flag on(bringing_);
  late_->finishLate();
  if (gesture_ && gesture_->left) (void)cancelGesture();  // (its last step never came: what it had until then is not what was to stay)
}

Status DocumentStore::leaveGesture() {
  if (!inGesture()) return Error{ErrorCode::InvalidArgument, "no gesture in progress", {}};
  if (!waiting()) return Error{ErrorCode::InvalidArgument, "no late edit to leave it to", {}};
  gesture_->left = true;
  return Ok{};
}

Status DocumentStore::commitLate(uint64_t place, std::string_view label) {
  const Flag on(bringing_);
  if (gesture_ && !label.empty()) gesture_->label = std::string(label);
  latePlace_ = place;
  Status s = commitGesture();
  latePlace_ = 0;
  return s;
}

Status DocumentStore::dispatchLate(const Command& c, uint64_t place) {
  const Flag on(bringing_);
  latePlace_ = place;
  Status s = dispatch(c);
  latePlace_ = 0;
  return s;
}

Result<Applied> applyAway(Snapshot before, const Command& c, IdSource idsBefore, IdSource ids) {
  Applied out{std::move(before), nullptr, {}, std::string(label(c)), idsBefore, ids};
  Result<Snapshot> r = apply(out.before, c, out.changes);
  if (!r) return std::move(r).error();
  out.after = std::move(r).value();
  return out;
}

Status DocumentStore::dispatchLate(Applied a, uint64_t place) {
  if (!takes(a)) return Error{ErrorCode::InvalidArgument, "the document has changed since", {}};
  const Flag on(bringing_);
  coalesceKey_ = 0;
  last_ = &empty_;
  ids_ = a.ids;
  if (a.after == current_) return Ok{};
  const Snapshot before = std::exchange(current_, std::move(a.after));
  latePlace_ = place;
  record(std::move(a.label), before, std::move(a.changes), view_.circuitHomes);
  last_ = &history_.entries().back().changes;
  notify(StoreEventKind::Dispatch, before, current_, *last_);
  return Ok{};
}

void DocumentStore::record(std::string label, const Snapshot& before, ChangeSet changes, CircuitPlacesPtr homes) {
  const uint64_t at = latePlace_ != 0 ? std::exchange(latePlace_, 0) : nextPlace();
  made_ = std::max(made_, at);
  history_.push(History::Entry{std::move(label), before, current_, std::move(changes), at, at, std::move(homes)});
}

Status DocumentStore::dispatchCoalescing(const Command& c, uint64_t key) {
  settle();
  const bool join = key != 0 && key == coalesceKey_ && !gesture_ && history_.cursor() == coalesceAt_ &&
                    coalesceAt_ == history_.entries().size() && coalesceAt_ > 0;
  if (!join) {
    Status s = dispatch(c);
    if (s && key != 0 && !gesture_ && history_.cursor() == history_.entries().size() && history_.cursor() > 0 &&
        last_ == &history_.entries().back().changes) {  // it recorded an entry: later ones with `key` may join it
      coalesceKey_ = key;
      coalesceAt_ = history_.cursor();
    }
    return s;
  }
  step_.clear();
  last_ = &empty_;
  Result<Snapshot> r = apply(current_, c, step_);
  if (!r) return std::move(r).error();
  Snapshot next = std::move(r).value();
  if (next == current_) return Ok{};
  Snapshot before = std::move(current_);
  current_ = std::move(next);
  step_.normalize();
  history_.amendLast(current_, step_);
  last_ = &step_;
  notify(StoreEventKind::Dispatch, before, current_, step_);
  return Ok{};
}

Status DocumentStore::dispatch(const Command& c) {
  settle();
  coalesceKey_ = 0;
  step_.clear();
  last_ = &empty_;
  Result<Snapshot> r = apply(current_, c, step_);
  if (!r) return std::move(r).error();
  Snapshot next = std::move(r).value();
  if (next == current_) return Ok{};
  Snapshot before = std::move(current_);
  current_ = std::move(next);
  if (gesture_) {
    if (Gesture& g = *gesture_; g.replacing && before == g.stepResult) {  // AQ.21: between two replacing steps
      ChangeSet same;
      if (Result<Snapshot> under = apply(g.stepBase, c, same); under) {
        g.stepBase = std::move(under).value();
        g.stepResult = current_;
      }
    }
    if (gesture_->label.empty()) gesture_->label = std::string(label(c));
    gesture_->changes.merge(step_);
    last_ = &step_;
    notify(StoreEventKind::Dispatch, before, current_, step_);
  } else {
    record(std::string(label(c)), before, std::move(step_), view_.circuitHomes);  // (nobody has heard of the edit yet)
    step_.clear();  // moved-from: make it a valid empty set again
    last_ = &history_.entries().back().changes;
    notify(StoreEventKind::Dispatch, before, current_, *last_);
  }
  return Ok{};
}

Status DocumentStore::dispatchAway(Applied a, std::optional<Applied> base) {
  if (!takesAway(a, base)) return Error{ErrorCode::InvalidArgument, "the document has changed since", {}};
  coalesceKey_ = 0;
  last_ = &empty_;
  ids_ = a.ids;
  if (a.after == current_) return Ok{};
  Gesture& g = *gesture_;
  if (replacing()) g.stepBase = std::move(base->after), g.stepResult = a.after;
  if (g.label.empty()) g.label = std::move(a.label);
  step_ = std::move(a.changes);
  g.changes.merge(step_);
  last_ = &step_;
  const Snapshot before = std::exchange(current_, std::move(a.after));
  notify(StoreEventKind::Dispatch, before, current_, step_);
  return Ok{};
}

Status DocumentStore::dispatchReplacing(const Command& c) {
  if (!gesture_) return Error{ErrorCode::InvalidArgument, "no gesture in progress", {}};
  coalesceKey_ = 0;
  Gesture& g = *gesture_;
  const bool replace = g.replacing && current_ == g.stepResult;  // nothing else was dispatched since the last step
  step_.clear();
  last_ = &empty_;
  Result<Snapshot> r = apply(replace ? g.stepBase : current_, c, step_);
  if (!r) return std::move(r).error();
  return replaceStep(std::move(r).value(), replace, label(c));
}

Status DocumentStore::dispatchReplacing(Applied a) {
  if (!takesStep(a)) return Error{ErrorCode::InvalidArgument, "the document has changed since", {}};
  coalesceKey_ = 0;
  last_ = &empty_;
  ids_ = a.ids;
  step_ = std::move(a.changes);
  return replaceStep(std::move(a.after), replacing(), a.label);
}

Status DocumentStore::replaceStep(Snapshot next, bool replace, std::string_view said) {
  Gesture& g = *gesture_;
  std::optional<Flag> on;
  if (g.left) on.emplace(bringing_);  // (as dispatchLate: who hears of it may ask for settled())
  if (!replace) {
    g.stepBase = current_;
    g.stepChanges.clear();
  }
  g.replacing = true;
  // What listeners must look at: this step's changes and those of the step it undoes.
  ChangeSet touched = g.stepChanges;
  touched.merge(step_);
  touched.normalize();
  g.stepChanges = std::move(step_);
  step_.clear();
  g.stepResult = next;
  if (next == current_) return Ok{};
  if (g.label.empty()) g.label = std::string(said);
  g.changes.merge(touched);
  step_ = std::move(touched);
  last_ = &step_;
  Snapshot before = std::move(current_);
  current_ = std::move(next);
  notify(StoreEventKind::Dispatch, before, current_, step_);
  return Ok{};
}

Status DocumentStore::beginGesture(std::string label) {
  settle();
  coalesceKey_ = 0;
  if (gesture_) return Error{ErrorCode::InvalidArgument, "a gesture is already in progress", {}};
  gesture_ = Gesture{std::move(label), current_, {}};
  gesture_->homes = view_.circuitHomes;
  return Ok{};
}

Status DocumentStore::commitGesture() {
  if (!gesture_) return Error{ErrorCode::InvalidArgument, "no gesture in progress", {}};
  Gesture g = std::move(*gesture_);
  gesture_.reset();
  last_ = &empty_;
  if (current_ == g.base) {  // nothing changed (or changed and changed back to the same pointer)
    view_.circuitHomes = homesAgain(g.homes, view_.circuitHomes, *current_);
    notify(StoreEventKind::GestureCommit, current_, current_, empty_, true);
    return Ok{};
  }
  g.changes.normalize();
  record(g.label.empty() ? std::string("Edit") : std::move(g.label), g.base, std::move(g.changes), std::move(g.homes));
  last_ = &history_.entries().back().changes;
  notify(StoreEventKind::GestureCommit, current_, current_, *last_);
  return Ok{};
}

bool DocumentStore::gestureChanged(const ParamRef& r) const noexcept {
  return gesture_ && std::find(gesture_->changes.params.begin(), gesture_->changes.params.end(), r) != gesture_->changes.params.end();
}

bool DocumentStore::gestureChanged(DeviceId d) const noexcept {
  return gesture_ && std::any_of(gesture_->changes.params.begin(), gesture_->changes.params.end(),
                                 [&](const ParamRef& r) { return r.kind == ParamKind::DeviceParam && r.owner == d.value; });
}

Status DocumentStore::cancelGesture() {
  if (!gesture_) return Error{ErrorCode::InvalidArgument, "no gesture in progress", {}};
  Gesture g = std::move(*gesture_);
  gesture_.reset();
  last_ = &empty_;
  view_.circuitHomes = homesAgain(g.homes, view_.circuitHomes, *g.base);
  if (current_ == g.base) {
    notify(StoreEventKind::GestureCancel, current_, current_, empty_, true);
    return Ok{};
  }
  g.changes.normalize();
  step_ = std::move(g.changes);
  last_ = &step_;
  Snapshot before = std::move(current_);
  current_ = std::move(g.base);
  notify(StoreEventKind::GestureCancel, before, current_, step_);
  return Ok{};
}

bool DocumentStore::undo() {
  coalesceKey_ = 0;
  if (inGesture()) return false;
  if (waiting()) {
    late_->dropLate();
    return true;
  }
  const History::Entry* e = history_.stepBack(nextPlace(), view_.circuitHomes);
  if (!e) return false;
  Snapshot before = std::move(current_);
  current_ = e->before;
  last_ = &e->changes;
  notify(StoreEventKind::Undo, before, current_, e->changes);
  return true;
}

bool DocumentStore::redo() {
  settle();
  coalesceKey_ = 0;
  if (gesture_) return false;
  const History::Entry* e = history_.stepForward(nextPlace(), view_.circuitHomes);
  if (!e) return false;
  Snapshot before = std::move(current_);
  current_ = e->after;
  last_ = &e->changes;
  notify(StoreEventKind::Redo, before, current_, e->changes);
  return true;
}

void DocumentStore::reset(Snapshot s) {
  if (late_ != nullptr)
    for (size_t n = late_->late(); n > 0; --n) late_->dropLate();
  coalesceKey_ = 0;
  gesture_.reset();
  history_.clear();
  last_ = &empty_;
  ids_.reserveThrough(maxEntityId(*s));
  Snapshot before = std::move(current_);
  current_ = std::move(s);
  serial_ = nextSerial();
  notify(StoreEventKind::Reset, before, current_, empty_);
}

void DocumentStore::relocateSamples(std::span<const SampleRef> updated, Snapshot* kept) {
  if (updated.empty()) return;
  // Old snapshot → new one, so entries sharing a snapshot (entry i's after = entry i + 1's before) keep sharing it.
  std::unordered_map<const Project*, Snapshot> done;
  auto remap = [&](const Snapshot& s) -> Snapshot {
    if (!s) return s;
    if (const auto it = done.find(s.get()); it != done.end()) return it->second;
    Snapshot out = s;
    if (s->samples) {
      SampleList list = *s->samples;
      bool changed = false;
      for (const SampleRef& u : updated)
        for (SampleRef& r : list)
          if (r.id == u.id && !(r == u)) {
            r = u;
            changed = true;
          }
      if (changed) {
        auto np = std::make_shared<Project>(*s);
        np->samples = std::make_shared<const SampleList>(std::move(list));
        out = std::move(np);
      }
    }
    done.emplace(s.get(), out);
    return out;
  };
  Snapshot before = current_;
  current_ = remap(current_);
  history_.remap(remap);
  if (gesture_) {
    gesture_->base = remap(gesture_->base);
    gesture_->stepBase = remap(gesture_->stepBase);  // (memoised: the step's result stays current_ when it was)
    gesture_->stepResult = remap(gesture_->stepResult);
  }
  if (kept != nullptr) *kept = remap(*kept);
  if (current_ == before) return;
  // Its own ChangeSet: a relocation may run inside another notification (a listener resolving a dropped sample), whose
  // event still refers to step_; lastChanges() keeps describing the last dispatch.
  ChangeSet cs;
  cs.mark(kChangeMeta);
  for (const SampleRef& u : updated) cs.samples.push_back(u.id);
  cs.normalize();
  notify(StoreEventKind::SamplesRelocated, before, current_, cs);
}

void DocumentStore::amendPluginValues(DeviceId device, std::string_view patch, std::span<const DeviceValue> values) {
  if (values.empty()) return;
  std::unordered_map<const Project*, Snapshot> done;
  ChangeSet now;  // what the current document's amendment touched
  auto amend = [&](const Snapshot& s, ChangeSet& cs) -> Snapshot {
    const Device* d = s ? findDevice(*s, device).device : nullptr;
    if (d == nullptr || d->patch != patch) return s;
    Batch b{"Plugin Values", {}};
    for (const DeviceValue& v : values)
      if (const DeviceValue* cur = d->param(v.name); cur != nullptr && cur->value != v.value)
        b.commands.push_back(Command{SetDeviceParam{device, v.name, v.value}});
    if (b.commands.empty()) return s;
    Result<Snapshot> r = apply(s, Command{std::move(b)}, cs);
    return r ? std::move(r).value() : s;
  };
  auto remap = [&](const Snapshot& s) -> Snapshot {
    if (!s) return s;
    if (const auto it = done.find(s.get()); it != done.end()) return it->second;
    ChangeSet scratch;
    Snapshot out = amend(s, scratch);
    done.emplace(s.get(), out);
    return out;
  };
  Snapshot before = current_;
  current_ = amend(current_, now);
  done.emplace(before.get(), current_);
  history_.remap(remap);
  if (gesture_) {
    gesture_->base = remap(gesture_->base);
    gesture_->stepBase = remap(gesture_->stepBase);
    gesture_->stepResult = remap(gesture_->stepResult);
  }
  if (current_ == before) return;
  now.normalize();
  notify(StoreEventKind::PluginValues, before, current_, now);
}

ListenerId DocumentStore::subscribe(Listener l) {
  const ListenerId id = nextListener_++;
  listeners_.push_back({id, std::make_unique<Listener>(std::move(l)), true});
  return id;
}

ListenerId DocumentStore::subscribeToEnds(Listener l) {
  const ListenerId id = subscribe(std::move(l));
  listeners_.back().ends = true;
  return id;
}

void DocumentStore::unsubscribe(ListenerId id) noexcept {
  for (size_t i = 0; i < listeners_.size(); ++i)
    if (listeners_[i].id == id) {
      if (notifyDepth_ > 0) {  // a notification may be inside this listener or about to reach an index past it
        listeners_[i].live = false;
        removedWhileNotifying_ = true;
      } else {
        listeners_.erase(listeners_.begin() + static_cast<std::ptrdiff_t>(i));
      }
      return;
    }
}

void DocumentStore::notify(StoreEventKind kind, const Snapshot& before, const Snapshot& after,
                           const ChangeSet& changes, bool endOnly) {
  if (listeners_.empty()) return;
  const StoreEvent ev{kind, before, after, changes};
  // Index loop over a vector that may grow (a listener subscribing another: it hears this event too, as before) or
  // have entries flagged dead; nothing is erased until the outermost notification ends.
  ++notifyDepth_;
  for (size_t i = 0; i < listeners_.size(); ++i)
    if (listeners_[i].live && (!endOnly || listeners_[i].ends)) {
      Listener* fn = listeners_[i].fn.get();  // stable while the vector reallocates
      (*fn)(ev);
    }
  if (--notifyDepth_ == 0 && removedWhileNotifying_) {
    removedWhileNotifying_ = false;
    std::erase_if(listeners_, [](const Entry& e) { return !e.live; });
  }
}

}  // namespace pq::doc
