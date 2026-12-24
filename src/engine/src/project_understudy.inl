// AF.2: what a unit's understudy does (project_program.h "Understudies"). The end of project_program.cpp.

namespace pq::engine {

namespace {
// Live notes and auditions (live_input.h: 0xE0000000 and up): a key that is played while the unit wakes.
constexpr uint32_t kPlayedNoteBase = 0xE0000000u;

bool playedNote(const EventList& l) noexcept {  // RT-safe
  for (uint32_t i = 0; i < l.count; ++i)
    if (l.events[i].kind == NoteEventKind::NoteOn && l.events[i].noteId >= kPlayedNoteBase) return true;
  return false;
}

void matchBlock(BlockMatch& m, const float* a, const float* b, uint32_t n) noexcept {  // RT-safe
  __m256 aa = _mm256_setzero_ps(), bb = aa, ab = aa, ee = aa;
  uint32_t f = 0;
  for (; f + 8 <= n; f += 8) {
    const __m256 x = _mm256_loadu_ps(a + f), y = _mm256_loadu_ps(b + f), d = _mm256_sub_ps(x, y);
    aa = _mm256_fmadd_ps(x, x, aa);
    bb = _mm256_fmadd_ps(y, y, bb);
    ab = _mm256_fmadd_ps(x, y, ab);
    ee = _mm256_fmadd_ps(d, d, ee);
  }
  auto sum = [](__m256 v) noexcept {
    alignas(32) float t[8];
    _mm256_store_ps(t, v);
    double s = 0.0;
    for (float x : t) s += static_cast<double>(x);
    return s;
  };
  m.aa += sum(aa);
  m.bb += sum(bb);
  m.ab += sum(ab);
  m.ee += sum(ee);
  for (; f < n; ++f) {
    const double x = a[f], y = b[f];
    m.aa += x * x;
    m.bb += y * y;
    m.ab += x * y;
    m.ee += (x - y) * (x - y);
  }
}

// dst = from + g · (to − from), g = (pos + f + 1) / len, divided by the level two signals of correlation `rho` have at
// g (1 / sqrt(1 − 2 g (1 − g) (1 − rho)): 1 at both ends, and everywhere at rho = 1).
void levelFade(float* dst, const float* from, const float* to, uint32_t n, uint32_t pos, uint32_t len, float rho) noexcept {  // RT-safe
  if (rho >= 0.9999f) {
    crossfade(dst, from, to, n, pos, len);
    return;
  }
  const float inv = 1.0f / static_cast<float>(len), k = 2.0f * (1.0f - rho);
  for (uint32_t f = 0; f < n; ++f) {
    const float g = std::min(1.0f, static_cast<float>(pos + f + 1) * inv);
    const float a = from[f], b = to[f];
    dst[f] = (a + g * (b - a)) / std::sqrt(1.0f - k * g * (1.0f - g));
  }
}
}  // namespace

ProjectProgram::Unit::~Unit() {
  delete understudy.load(std::memory_order_relaxed);
  for (Packet* p : inflight) delete p;
}

Status ProjectProgram::setUnderstudy(uint32_t unitIndex, UnitImage ui) {
  std::lock_guard lock(mutex_);
  collectLocked();
  if (unitIndex >= units_.size()) return projectError(ErrorCode::InvalidArgument, "no unit " + std::to_string(unitIndex));
  if (!topoInflight_.empty() && topoInflight_.back()->seq > topoCurrent_.load(std::memory_order_acquire))
    return projectError(ErrorCode::Overflow, "a topology change is pending; retry after the audio thread has switched");
  Unit& U = *units_[unitIndex];
  if (U.understudy.load(std::memory_order_relaxed) != nullptr) return projectError(ErrorCode::InvalidArgument, "the unit has an understudy");
  if (ui.image != nullptr && ui.image->io().hasVoiceStages) return projectError(ErrorCode::InvalidArgument, "an understudy has no voices");
  auto us = std::make_unique<Understudy>();
  us->unit.cfg.name = U.cfg.name + " (understudy)";
  std::vector<float*> own;
  for (const BusRef& r : ui.out)
    if (r.bus < stores_.size() && r.channel < stores_[r.bus]->width) own.push_back(stores_[r.bus]->channel(r.channel));
  PublishInfo info;
  auto made = makePacket(us->unit, unitIndex, layout_, stores_, own, std::move(ui), {}, info);
  if (!made.ok()) return made.error();
  Packet* p = made.value().release();
  us->unit.inflight.push_back(p);
  us->unit.last = us->unit.cur = p;
  us->slot.unit = &us->unit;
  us->slot.own = own;
  us->slot.ownStores.assign(p->outStores.begin(), p->outStores.end());
  us->savedSilent.assign(us->slot.ownStores.size(), 0);
  us->saved = AlignedBuffer<float>(static_cast<size_t>(std::max<size_t>(own.size(), 1)) * stride_);
  for (const auto& s : stores_)
    if (std::find(p->outStores.begin(), p->outStores.end(), s.get()) != p->outStores.end() ||
        std::find(p->inStores.begin(), p->inStores.end(), s.get()) != p->inStores.end())
      us->stores.push_back(s);
  Understudy* raw = us.release();
  U.understudy.store(raw, std::memory_order_release);  // (asked for nothing: the audio thread leaves it alone)
  if (!coveredLocked(U, std::span<const BusStore* const>(p->inStores.data(), p->inStores.size()),
                     std::span<const uint32_t>(p->clipSlots.data(), p->clipSlots.size())))
    if (Status st = pushGraphLocked(makeGraph(*topoInflight_.back())); !st.ok()) {
      U.understudy.store(nullptr, std::memory_order_release);
      reclaimer_.retire(raw, [](void* q) noexcept { delete static_cast<Understudy*>(q); });
      return st.error();
    }
  raw->graphSeq = graphLast_->seq;
  understudies_.fetch_add(1, std::memory_order_acq_rel);
  return Ok{};
}

Status ProjectProgram::dropUnderstudy(uint32_t unit) {
  std::lock_guard lock(mutex_);
  if (unit >= units_.size()) return projectError(ErrorCode::InvalidArgument, "no unit " + std::to_string(unit));
  Unit& U = *units_[unit];
  Understudy* us = U.understudy.load(std::memory_order_relaxed);
  if (us == nullptr) return Ok{};
  const auto want = static_cast<SleepWant>(us->want.load(std::memory_order_acquire));
  if (us->pubPhase.load(std::memory_order_acquire) != static_cast<uint8_t>(SleepPhase::Live) ||
      want == SleepWant::Sleep || want == SleepWant::SleepUnheard)
    return projectError(ErrorCode::Overflow, "unit '" + U.cfg.name + "': its understudy still plays");
  U.understudy.store(nullptr, std::memory_order_release);
  understudies_.fetch_sub(1, std::memory_order_acq_rel);
  reclaimer_.retire(us, [](void* q) noexcept { delete static_cast<Understudy*>(q); });
  collectLocked();
  return Ok{};
}

bool ProjectProgram::askSleep(uint32_t unit, SleepWant want, uint32_t calmWindows) {
  std::lock_guard lock(mutex_);
  if (unit >= units_.size()) return false;
  Understudy* us = units_[unit]->understudy.load(std::memory_order_relaxed);
  if (us == nullptr) return false;
  us->calmWindows.store(std::max(calmWindows, kSleepCalmWindows), std::memory_order_relaxed);
  us->want.store(static_cast<uint8_t>(want), std::memory_order_release);
  return true;
}

SleepInfo ProjectProgram::sleepInfo(uint32_t unit) const {
  std::lock_guard lock(mutex_);
  SleepInfo i;
  if (unit >= units_.size()) return i;
  const Understudy* us = units_[unit]->understudy.load(std::memory_order_relaxed);
  if (us == nullptr) return i;
  i.understudy = true;
  i.phase = static_cast<SleepPhase>(us->pubPhase.load(std::memory_order_acquire));
  i.cleared = us->live.load(std::memory_order_acquire) == Understudy::Clean;
  i.windows = us->pubWindows.load(std::memory_order_relaxed);
  i.agreed = us->pubAgreed.load(std::memory_order_relaxed);
  i.sounded = us->pubSounded.load(std::memory_order_relaxed);
  i.differenceDb = us->pubDb.load(std::memory_order_relaxed);
  i.starved = us->pubStarved.load(std::memory_order_acquire) != 0;
  i.evicted = us->pubEvicted.load(std::memory_order_acquire) != 0;
  return i;
}

// Off the audio thread, while the unit sleeps: its live side as if it had just been built (its images' state, its
// voices), so that waking starts from nothing instead of from what sounded when it fell asleep.
bool ProjectProgram::clearSleeper(uint32_t unit) {
  std::lock_guard lock(mutex_);
  if (unit >= units_.size()) return false;
  Unit& U = *units_[unit];
  Understudy* us = U.understudy.load(std::memory_order_relaxed);
  if (us == nullptr || us->pubPhase.load(std::memory_order_acquire) != static_cast<uint8_t>(SleepPhase::Asleep)) return false;
  uint8_t s = Understudy::Rough;
  if (!us->live.compare_exchange_strong(s, Understudy::Clearing, std::memory_order_acq_rel)) return s == Understudy::Clean;
  // (cur: the audio thread wrote it before it gave the live side back)
  if (U.cur != nullptr) {
    resetArena(U.cur->image->stateLayout(), U.cur->image->stateArena());
    U.cur->image->stateReset();
  }
  if (U.voices) U.voices->silence();
  us->live.store(Understudy::Clean, std::memory_order_release);
  return true;
}

// The block's first step, before the hook: what was asked becomes phases (a waking unit's notes start again in the
// hook's timeline, so they are there when its live side runs this very block).
void ProjectProgram::stepUnderstudies(uint32_t n) noexcept {  // RT-safe
  const Topology& t = *topo_;
  for (size_t i = 0; i < t.order.size(); ++i) {
    if (t.alive[i].load(std::memory_order_relaxed) == 0) continue;
    Unit& U = *t.order[i].unit;
    Understudy* us = U.understudy.load(std::memory_order_acquire);
    if (us == nullptr) continue;
    if (us->phase == SleepPhase::Live) {
      const auto asked = static_cast<SleepWant>(us->want.load(std::memory_order_acquire));
      if (asked == SleepWant::Live || asked == SleepWant::Urgent) us->pubStarved.store(0, std::memory_order_relaxed);
    } else if (us->phase != SleepPhase::Listening && us->phase != SleepPhase::Waking && cfg_.clipAhead.fn != nullptr &&
               us->pubStarved.load(std::memory_order_relaxed) == 0 && us->unit.cur != nullptr) {
      int64_t ahead = INT64_MAX;
      for (uint32_t k : us->unit.cur->clipSlots) ahead = std::min(ahead, cfg_.clipAhead.fn(cfg_.clipAhead.user, k));
      us->dry = static_cast<double>(ahead) < kSleepAheadSeconds * cfg_.sampleRate ? us->dry + n : 0;
      if (static_cast<double>(us->dry) >= kSleepDrySeconds * cfg_.sampleRate) us->pubStarved.store(1, std::memory_order_release);
    } else {
      us->dry = 0;
    }
    const SleepWant want = us->wanted();
    const bool sleep = want == SleepWant::Sleep || want == SleepWant::SleepUnheard;
    switch (us->phase) {
      case SleepPhase::Live:
        if (sleep && us->pubEvicted.load(std::memory_order_relaxed) == 0 && U.cur != nullptr && us->graphSeq <= graph_->seq)
          us->enter(SleepPhase::Listening);
        break;
      case SleepPhase::Listening:
        if (!sleep) us->enter(SleepPhase::Live);
        break;
      case SleepPhase::FallingAsleep:
        if (!sleep) {  // back: the same fade from where it stands
          const uint32_t back = us->len - std::min(us->pos, us->len);
          us->fade(SleepPhase::Waking, us->len, 1.0f);
          us->pos = back;
        }
        break;
      case SleepPhase::Asleep:
        if (!sleep && us->live.load(std::memory_order_acquire) == Understudy::Clean) {
          us->live.store(Understudy::Held, std::memory_order_relaxed);  // (this thread's from here on)
          us->enter(SleepPhase::Hidden);
          resumeLive(U);
        }
        break;
      default: break;
    }
  }
}

// The live side of a unit that slept runs again.
void ProjectProgram::resumeLive(Unit& U) noexcept {  // RT-safe
  U.quietBlocks = 0;
  if (U.cur != nullptr) U.cur->paramsMoved = true;  // (it stood still: whatever moved meanwhile counts as moved now)
  U.dormant = U.tailsDone = false;
  if (cfg_.restartNotes.fn != nullptr && U.cfg.eventSlot != kNoSlot) cfg_.restartNotes.fn(cfg_.restartNotes.user, U.cfg.eventSlot);
}

// Asleep: the live side takes a new image without running it. False: it is being cleared (next block).
bool ProjectProgram::installAsleep(Unit& U, const Slot& s, Understudy& us) noexcept {  // RT-safe
  const std::optional<uint8_t> was = us.claim();
  if (!was) return false;
  install(U, s, U.next, true);
  U.next = nullptr;
  us.live.store(*was, std::memory_order_release);
  return true;
}

// Its bus is gone, so it cannot wait for its live side to be cleared as a waking unit does: voices that are still as they
// were when it fell asleep end first (the note-offs of the time it slept were dropped with its events).
void ProjectProgram::evictUnderstudy(Unit& U) noexcept {  // RT-safe (its live side is held: maybeSwitchTopology)
  Understudy* us = U.understudy.load(std::memory_order_acquire);
  if (us == nullptr) return;
  if (us->phase != SleepPhase::Live) {
    if (us->phase == SleepPhase::Asleep) U.endVoices = us->held != Understudy::Clean;
    us->enter(SleepPhase::Live);
    resumeLive(U);
  }
  us->held.reset();
  us->live.store(Understudy::Held, std::memory_order_release);  // (it never sleeps again: nobody else's any more)
  us->pubEvicted.store(1, std::memory_order_release);
}

// The unit's task while it has an understudy that is not idle beside the live side.
bool ProjectProgram::runUnderstudy(Unit& U, const Slot& s, Understudy& us, uint32_t frames, int64_t time, WorkerLocal& w) noexcept {  // RT-safe
  if (us.phase == SleepPhase::Asleep) {
    if (U.next != nullptr) (void)installAsleep(U, s, us);
    TapWriteMute mute;  // (its image's taps, if it shares any with the live one's)
    (void)runUnit(us.unit, us.slot, frames, time, w);
    return false;
  }
  // Both run, one after the other into the same buses: the understudy first, its block saved. (An idle unit does not
  // write its buses again, which the other side has written since: so none stays idle here.)
  us.unit.idle = false;
  {
    TapWriteMute mute;
    (void)runUnit(us.unit, us.slot, frames, time, w);
  }
  const size_t C = us.slot.own.size();
  for (size_t c = 0; c < C; ++c) std::memcpy(us.saved.data() + c * stride_, us.slot.own[c], sizeof(float) * frames);
  for (size_t b = 0; b < us.savedSilent.size(); ++b) us.savedSilent[b] = us.slot.ownStores[b]->silent ? 1 : 0;
  U.idle = false;
  const bool swapping = runUnit(U, s, frames, time, w);

  // How far they agree, in windows of kSleepWindowSeconds.
  for (size_t c = 0; c < C; ++c) matchBlock(us.match, us.slot.own[c], us.saved.data() + c * stride_, frames);
  us.matchFrames += frames;
  us.ran += frames;
  const auto window = static_cast<uint32_t>(kSleepWindowSeconds * cfg_.sampleRate);
  if (us.matchFrames >= window) {
    const BlockMatch& m = us.match;
    const double n = static_cast<double>(us.matchFrames) * static_cast<double>(std::max<size_t>(C, 1));
    const double level = std::max(m.aa, m.bb);
    const bool finite = std::isfinite(m.aa) && std::isfinite(m.bb);
    const bool sounds = finite && level > kSleepQuietPower * n;
    const bool agrees = finite && (m.ee <= kSleepAgreePower * level || m.ee <= kSleepFloorPower * n);
    ++us.windows;
    us.agreed = agrees ? us.agreed + 1 : 0;
    us.sounded = agrees ? us.sounded + (sounds ? 1u : 0u) : 0;
    us.lastRho = m.aa > 0.0 && m.bb > 0.0 && finite ? static_cast<float>(std::clamp(m.ab / std::sqrt(m.aa * m.bb), 0.0, 1.0)) : 1.0f;
    if (sounds) us.pubDb.store(static_cast<float>(10.0 * std::log10(std::max(m.ee, 1e-30) / level)), std::memory_order_relaxed);
    us.pubWindows.store(us.windows, std::memory_order_relaxed);
    us.pubAgreed.store(us.agreed, std::memory_order_relaxed);
    us.pubSounded.store(us.sounded, std::memory_order_relaxed);
    us.match = {};
    us.matchFrames = 0;
  }
  const SleepWant want = us.wanted();
  auto frames_ = [&](double seconds) noexcept { return static_cast<uint32_t>(seconds * cfg_.sampleRate); };
  // A key played while it wakes sounds at once and at full level: what is left of the wait and the fade takes 5 ms.
  if ((us.phase == SleepPhase::Hidden || us.phase == SleepPhase::Waking) && (U.voices || U.cfg.eventSlot != kNoSlot) &&
      playedNote(U.eventBuf.list())) {
    const uint32_t quick = frames_(kSleepKeySeconds);
    if (us.phase == SleepPhase::Hidden) us.fade(SleepPhase::Waking, quick, us.lastRho);
    else if (us.len > quick) {
      us.pos = static_cast<uint32_t>(static_cast<uint64_t>(us.pos) * quick / us.len);
      us.len = quick;
    }
  }
  // What is heard: the live side (its block is in the buses), the understudy, or a fade.
  bool faded = true;
  switch (us.phase) {
    case SleepPhase::Hidden:
      for (size_t c = 0; c < C; ++c) std::memcpy(us.slot.own[c], us.saved.data() + c * stride_, sizeof(float) * frames);
      for (size_t b = 0; b < us.savedSilent.size(); ++b) us.slot.ownStores[b]->silent = us.savedSilent[b] != 0;
      faded = false;
      break;
    case SleepPhase::FallingAsleep:
      for (size_t c = 0; c < C; ++c)
        levelFade(us.slot.own[c], us.slot.own[c], us.saved.data() + c * stride_, frames, us.pos, us.len, us.rho);
      break;
    case SleepPhase::Waking:
      for (size_t c = 0; c < C; ++c)
        levelFade(us.slot.own[c], us.saved.data() + c * stride_, us.slot.own[c], frames, us.pos, us.len, us.rho);
      break;
    default: faded = false; break;
  }
  if (faded) {
    for (size_t b = 0; b < us.savedSilent.size(); ++b)
      us.slot.ownStores[b]->silent = us.slot.ownStores[b]->silent && us.savedSilent[b] != 0;
    us.pos += frames;
    if (us.pos >= us.len) {
      if (us.phase == SleepPhase::FallingAsleep && !swapping) {
        U.tailsDone = true;  // (what it still held is cleared before it runs again)
        us.live.store(Understudy::Rough, std::memory_order_release);
        us.enter(SleepPhase::Asleep);
      } else if (us.phase == SleepPhase::Waking) {
        us.enter(SleepPhase::Live);
        us.unit.idle = false;
      }
    }
  } else if (us.phase == SleepPhase::Listening) {
    // (`Unheard`: a muted unit; one window for the understudy's gains to settle)
    const bool ready = want == SleepWant::SleepUnheard ? us.windows != 0 : us.sounded >= kSleepSoundingWindows;
    if (ready && !swapping && (want == SleepWant::Sleep || want == SleepWant::SleepUnheard))
      us.fade(SleepPhase::FallingAsleep, frames_(kSleepFadeSeconds), 1.0f);
  } else if (us.phase == SleepPhase::Hidden) {
    const bool agrees = us.agreed >= us.calmWindows.load(std::memory_order_relaxed);
    if (want == SleepWant::Urgent ? us.ran >= frames_(kSleepWarmSeconds) && us.windows != 0 : agrees)
      us.fade(SleepPhase::Waking, frames_(us.agreed != 0 ? kSleepFadeSeconds : kSleepUrgentSeconds), us.agreed != 0 ? 1.0f : us.lastRho);
  }
  return swapping;
}

}  // namespace pq::engine
