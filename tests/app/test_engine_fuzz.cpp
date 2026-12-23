// SW.B3: engine robustness fuzz. A project (the empty one, or each loadable user project: tests/user_projects.h, skipped
// when absent) gets one extra MIDI track, "held": the default instrument into a Reverb, a clip with a note held for the
// whole run and short notes every two beats (tails). It plays through the real engine (ProjectLink → Engine → the
// device callback of a NullDevice in manual mode: every block runs on the test build's 2-thread chaos pool, MT.5) while
// SW.B2's edit generator (tests/document/fuzz_edits.h) changes everything else between blocks: the store's events go
// through the real path (onDocumentChange → lowering → the compile worker → ProjectCompiler → publish), with the
// interpreter alone or with the tiered JIT (a compiler with tierInstructions = 1: every new stage code gets a quick-tier
// first image, then its final image by the refine path — both counted and asserted). Bursts of edits alternate with
// quiet spells that last until the JIT has delivered every image and no unit plays a quick-tier image any more.
//
// Checks, every block:
//   - the output is finite and has no subnormal sample (FTZ holds on every audio thread: a denormal reaching the output
//     is the visible end of a denormal storm; the CPU cost of one is not measured here). The fuzz's own circuits can blow
//     up by design (a cable loop with gain, 0 / 0 in Math: Q?-SW.B3-a); the engine writes 0 for a non-finite output
//     sample (EngineStats::nonFiniteBlocks, reported), so this checks that guard;
//   - no allocation or free on the audio threads (the caller's block in an RtScope; the workers trap their own tasks and
//     fail the test). Locks are not instrumented (nothing traps a mutex): reviews cover them;
//   - the held track is untouched by every edit (FuzzOptions::protectedTracks: no edit picks it, its blocks or clips,
//     cables to it, solos another track or moves time), so its meter (peak and mean square per device block, the bus
//     the track's meter reads) must equal, bit for bit, the same project played by a second link that never sees an
//     edit (interpreter only: JIT == interpreter bit for bit, T1b.1-fix1): voices, reverb tails, state transfer through
//     every recompile / topology change / tier swap of the program around it. This is the "voices and tails carry
//     over" check, and the click check for everything that did not change;
//   - the click bound at swaps that are not caused by an edit (a JIT image becoming current with no edit and no
//     compile published within 16 blocks): the largest sample step in those two blocks is at most 4 × the largest
//     step in the 16 blocks either side + 1e-3. BR22.N: the SONG can make such a step by itself: an edit adds a Delay Tap
//     to the Master, the song is silent for its 0.5 s and then starts in mid-wave, whatever the images do (user projects
//     at seeds 304 and 359; it fell into a swap's window in 1 of 4 to 35 runs). So a step over the bound is judged by a
//     replay (EditLog): the same edits, compiled at the same blocks, without a JIT. A step the replay has at that place
//     too, half as large or more, is the song's; any other is the swap's click. Swaps an edit causes legitimately change the sound (crossfaded by the
//     program, SPEC §7.5); they are bounded only through the held track's exact check above.
// Storms (a second scenario): transport start / stop / continue, locates, loops (the link's and the document's, tiny
// ones too), tempo maps (steps, ramps, extremes), sample-rate and engine-block changes (ProjectLink::setEngine) and
// device restarts (the NullDevice closed and reopened, other buffer sizes) during playback, with the same per-block
// checks; afterwards the held track plays again and, with the JIT, every unit ends on its final image.
// The app's own path (a third case): a running NullDevice (its real-time thread), the compile worker and the JIT
// workers, nobody calling flush() / waitForJit(): quick-tier images are replaced by their final ones by themselves.
//
// Deterministic edit / storm sequences (fixed seeds, splitmix64); thread timing is not, so every check is an invariant
// that holds whatever the timing. Knobs: PQ_FUZZ_SEED=n (the empty-project fuzz with that seed only; PQ_FUZZ_PATH=jit | interp: one path),
// PQ_FUZZ_ONLY=<folder substring> (the user projects matching it; with PQ_FUZZ_SEED, with that seed), PQ_FUZZ_VERBOSE (every edit and block on stderr).

#include <doctest/doctest.h>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "../document/fuzz_edits.h"
#include "../support/blocks.h"
#include "../user_projects.h"
#include "pq/app/project_link.h"
#include "pq/compile/compile.h"
#include "pq/core/alloc_trap.h"
#include "pq/document/edit_clips.h"
#include "pq/document/edit_notes.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/lower.h"
#include "pq/document/serialize.h"
#include "pq/engine/null_device.h"
#include "pq/jit/compiler.h"

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;
namespace fz = pq::test::fuzz;

namespace {

const DeviceLibrary& library() {
  static std::unique_ptr<DeviceLibrary> lib = [] {
    auto r = app::loadDeviceLibrary();
    REQUIRE_MESSAGE(r.ok(), (r.ok() ? std::string() : r.error().message));
    return std::move(*r);
  }();
  return *lib;
}

std::unique_ptr<jit::Compiler> tieredCompiler() {
  jit::CompilerConfig cfg;
  cfg.tierInstructions = 1;  // every new stage code: a quick-tier first image, then its final image
  auto made = jit::Compiler::create(cfg);
  REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
  return std::move(made.value());
}

enum class Path { Interpreter, TieredJit };

LinkConfig linkConfig(jit::Compiler* tiered, bool compileThread, const std::string& projectDir) {
  LinkConfig c;
  c.compileThread = compileThread;
  c.debounceMs = 5.0;
  c.sleepAfterMs = 0.0f;
  c.jit = tiered != nullptr;
  if (tiered != nullptr) c.jitBackend = compile::jitUnitBackend(tiered, true);
  c.jitThreads = 2;  // a shared machine
  // Edits never wait for their JIT image (no hold): every JIT swap is an Instant one of an unchanged schedule, which
  // the click check relies on (a held edit's image is crossfaded in: a change of sound the edit caused).
  c.interpretBudget = 0.0f;
  c.projectDir = projectDir;
  return c;
}

std::unique_ptr<ProjectLink> makeLink(const LinkConfig& c, const Snapshot& s) {
  auto made = ProjectLink::create(c, s);
  REQUIRE_MESSAGE(made.ok(), (made.ok() ? std::string() : made.error().message));
  return std::move(made.value());
}

// The held track: the default instrument into a Reverb, a note held from 0 for 2048 beats, short notes every 2 beats
// for the first 512 (each leaves a reverb tail), on a fresh store's history (the fuzz's undo never removes it).
struct Held {
  Snapshot snap;
  TrackId track;
};

Held withHeldTrack(const Snapshot& base) {
  DocumentStore s(base);
  s.setDeviceLibrary(&library());
  auto run = [&](const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(s.dispatch(e->command).ok());
    return *e;
  };
  const TrackId t = run(ops::createTrack(*s.current(), s.ids(), TrackKind::Midi, {}, "SW.B3 held")).tracks.at(0);
  (void)test_blocks::addModule(s, t, "reverb");
  const ClipRef c = run(ops::insertEmptyClip(*s.current(), s.ids(), t, 0, 2048 * kPpq)).clips.at(0);
  std::vector<Note> notes;
  Note held;
  held.id = s.ids().note();
  held.start = 0;
  held.length = 2047 * kPpq;
  held.pitch = tuning::PitchId::fromDegree(0);
  held.velocity = 90.0f;
  notes.push_back(held);
  for (Ticks beat = 1; beat < 512; beat += 2) {
    Note n;
    n.id = s.ids().note();
    n.start = beat * kPpq;
    n.length = kPpq / 4;
    n.pitch = tuning::PitchId::fromDegree(7 + static_cast<int32_t>(beat % 5));
    n.velocity = 100.0f;
    notes.push_back(n);
  }
  (void)run(ops::addNotes(*s.current(), s.ids(), c, notes));
  return {s.current(), t};
}

struct PlayDevice {
  engine::NullDevice dev;
  uint32_t frames = 256;
  uint32_t rate = 48000;
  void open(ProjectLink& l, uint32_t sampleRate, uint32_t bufferFrames) {
    rate = sampleRate;
    frames = bufferFrames;
    engine::StreamConfig sc;
    sc.sampleRate = sampleRate;
    sc.bufferFrames = bufferFrames;
    sc.outputChannels = 2;
    const auto st = dev.open(sc, l.callback());
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  }
  ~PlayDevice() { dev.close(); }
};

// The per-block output checks of one device.
struct OutputCheck {
  float last[2] = {0.0f, 0.0f};
  uint64_t blocks = 0, nonFinite = 0, subnormal = 0, rtViolations = 0;
  std::string firstProblem;
  // Runs one device block (in an RtScope) and checks it; returns its largest sample step (across the block start too).
  float run(PlayDevice& d, const char* what) {
    rtViolations += alloc_trap::countRtViolations([&] { d.dev.processBlock(); });
    float step = 0.0f;
    for (uint32_t c = 0; c < 2; ++c) {
      const float* x = d.dev.output(c);
      for (uint32_t i = 0; i < d.frames; ++i) {
        const float v = x[i];
        if (!std::isfinite(v)) {
          if (nonFinite++ == 0 && firstProblem.empty())
            firstProblem = std::string(what) + ": non-finite sample at block " + std::to_string(blocks);
          continue;
        }
        if (v != 0.0f && std::fabs(v) < FLT_MIN) {
          if (subnormal++ == 0 && firstProblem.empty())
            firstProblem = std::string(what) + ": subnormal sample at block " + std::to_string(blocks);
        }
        step = std::max(step, std::fabs(v - last[c]));
        last[c] = v;
      }
    }
    ++blocks;
    return step;
  }
  void require() const {
    INFO(firstProblem);
    CHECK(nonFinite == 0);
    CHECK(subnormal == 0);
    CHECK(rtViolations == 0);
  }
};

bool sameLevel(const engine::BusLevel& a, const engine::BusLevel& b) {
  if (a.channels != b.channels) return false;
  for (uint32_t c = 0; c < a.channels; ++c)
    if (std::bit_cast<uint32_t>(a.peak[c]) != std::bit_cast<uint32_t>(b.peak[c]) ||
        std::bit_cast<uint32_t>(a.meanSquare[c]) != std::bit_cast<uint32_t>(b.meanSquare[c]))
      return false;
  return true;
}

// ---- the click check ----------------------------------------------------------------------------------------------

// What a link was told and when: enough to play the same edits again without a JIT (see "the click bound" above).
struct EditLog {
  struct Edit {
    uint64_t block;  // fed before this device block
    StoreEventKind kind;
    Snapshot before, after;
    ChangeSet changes;
  };
  struct Publish {
    uint64_t block;      // the device block that first played a compile's result ...
    size_t edits;        // ... made from the document after this many edits
    bool taken = false;  // `block` is the one the program switched its topology in (else: where the publish was seen)
  };
  std::vector<Edit> edits;
  std::vector<Publish> publishes;
  std::vector<size_t> begun{0};  // edits fed when compile i + 1 began (the first: the link's creation)
  uint64_t seen = 1;             // the last compile seen published
  void edit(uint64_t block, const StoreEvent& e) { edits.push_back({block, e.kind, e.before, e.after, e.changes}); }
  // Before an edit is fed and before each block: which compiles began, which published.
  void look(uint64_t block, const ProjectLink& l) {
    const uint64_t p = l.lastCompilePublished();  // (first: a compile may begin and publish between the two reads)
    while (begun.size() < l.compilesBegun()) begun.push_back(edits.size());
    if (p > seen) {
      seen = p;
      const bool taken = takenBy == p;
      publishes.push_back({taken ? takenAt : block, begun.at(p - 1), taken});
    }
  }
  // After each block (this thread is the audio thread): a topology the program took in it. It is the last published
  // compile's, taken late (it waited for fades), or the one's in flight, taken before the compile thread said it was done.
  uint64_t switches = 0, takenBy = 0, takenAt = 0;
  void played(uint64_t block, const engine::ProjectStats& st) {
    if (st.topologySwitches == switches) return;
    switches = st.topologySwitches;
    const bool inFlight = begun.size() > seen;
    if (!publishes.empty() && !publishes.back().taken && (!inFlight || block <= publishes.back().block + 1)) {
      publishes.back().block = block;
      publishes.back().taken = true;
    } else if (inFlight) {
      takenBy = begun.size();
      takenAt = block;
    }
  }
  // The largest sample step of each device block, played by a link that interprets. `early`: every compile's result is
  // published that many blocks before the live link was seen to have published it (see songMakes).
  std::vector<float> replay(const Snapshot& start, const std::string& projectDir, uint64_t blocks, uint64_t early = 0) const {
    auto made = makeLink(linkConfig(nullptr, false, projectDir), start);
    PlayDevice d;
    d.open(*made, 48000, 256);
    made->play(0);
    OutputCheck out;
    std::vector<float> steps;
    size_t fed = 0, next = 0;
    // Edits up to `count` that the live link had by `block` (a compile must not see one it did not have).
    auto feed = [&](size_t count, uint64_t block) {
      for (; fed < std::min(count, edits.size()) && edits[fed].block <= block; ++fed) {
        const Edit& e = edits[fed];
        made->onDocumentChange(StoreEvent{e.kind, e.before, e.after, e.changes});
      }
    };
    for (uint64_t b = 0; b < blocks; ++b) {
      for (; next < publishes.size() && publishes[next].block <= b + early; ++next) {
        feed(publishes[next].edits, b + early);
        made->flush();
      }
      feed(next < publishes.size() ? publishes[next].edits : edits.size(), b);
      steps.push_back(out.run(d, "replay"));
      if (b % 8 == 0) (void)made->playhead();
    }
    return steps;
  }
};

struct Step {
  uint64_t block = 0;
  float at = 0.0f, around = 0.0f;
};

// The step at a swap in block k (its block and the next) against the 16 blocks either side.
Step stepAt(const std::vector<float>& steps, uint64_t k) {
  Step s{k, std::max(steps.at(k), steps.at(k + 1)), 0.0f};
  for (uint64_t j = k - 16; j < k; ++j) s.around = std::max(s.around, steps[j]);
  for (uint64_t j = k + 2; j < k + 18; ++j) s.around = std::max(s.around, steps.at(j));
  return s;
}
bool overBound(const Step& s) { return s.at > 4.0f * s.around + 1e-3f; }

// Whether the song makes that step without any swap: the replay has one at least half as large in the check's window (no
// looser than at the very block: the live output has no other step of that size in the window, so it is the same event).
float replayedStep(const std::vector<float>& replayed, uint64_t k) {
  float m = 0.0f;
  for (uint64_t j = k - 16; j < std::min<uint64_t>(k + 18, replayed.size()); ++j) m = std::max(m, replayed[j]);
  return m;
}
bool isSong(const Step& s, const std::vector<float>& replayed) { return replayedStep(replayed, s.block) >= 0.5f * s.at; }

// A compile that only updates units is seen some blocks after the program took it (the compile thread's last steps, while
// blocks run every half millisecond), and a late sound's step depends on where in the wave it starts: the replay is tried with the
// publishes 0 .. kEarliest blocks earlier. `replays` keeps them (a run has few steps to judge, mostly none).
constexpr uint64_t kEarliest = 12;
bool songMakes(const Step& s, const EditLog& log, const Snapshot& start, const std::string& projectDir, uint64_t blocks,
               std::vector<std::vector<float>>& replays, std::string& text) {
  float largest = 0.0f;
  for (uint64_t early = 0; early <= kEarliest; ++early) {
    if (early == replays.size()) replays.push_back(log.replay(start, projectDir, blocks, early));
    largest = std::max(largest, replayedStep(replays[early], s.block));
    if (!isSong(s, replays[early])) continue;
    text += ", replayed without a JIT " + std::to_string(replayedStep(replays[early], s.block)) + " (publishes " +
            std::to_string(early) + " blocks earlier)";
    return true;
  }
  text += ", replayed without a JIT at most " + std::to_string(largest);
  return false;
}

// ---- the edit fuzz -------------------------------------------------------------------------------------------------

struct FuzzReport {
  uint32_t edits = 0, applied = 0, rounds = 0, swapsChecked = 0, songSteps = 0;
  app::JitStats jit;
};

FuzzReport engineFuzz(uint64_t seed, const Snapshot& base, const std::string& projectDir, jit::Compiler* tiered,
                      uint32_t rounds, uint32_t burstBlocks, uint32_t maxTracks) {
  const std::string what = std::string(tiered != nullptr ? "tiered JIT" : "interpreter");
  INFO("seed " << seed << " (" << what << ") project " << projectDir);
  const Held h = withHeldTrack(base);
  DocumentStore store(h.snap);
  store.setDeviceLibrary(&library());
  auto live = makeLink(linkConfig(tiered, true, projectDir), h.snap);
  auto ref = makeLink(linkConfig(nullptr, false, projectDir), h.snap);  // never edited: what the held track must play
  ProjectLink& L = *live;
  ProjectLink& R = *ref;
  EditLog log;
  uint64_t block = 0;
  const ListenerId sub = store.subscribe([&](const StoreEvent& e) {
    log.look(block, L);
    log.edit(block, e);
    L.onDocumentChange(e);
  });
  PlayDevice dl, dr;
  dl.open(L, 48000, 256);
  dr.open(R, 48000, 256);
  L.play(0);
  R.play(0);

  fz::FuzzOptions fo;
  fo.saveEvery = 0;
  fo.maxTracks = maxTracks;
  fo.checks = false;
  fo.extraBlocks = 400;  // compiles stay tens of ms: more edits per second of test
  fo.protectedTracks = {h.track};
  fz::Fuzzer fuzzer(seed, store, library(), fo);
  fz::Rng rng{seed ^ 0x5B3F00Dull};
  OutputCheck outL, outR;
  FuzzReport rep;
  const bool verbose = std::getenv("PQ_FUZZ_VERBOSE") != nullptr;
  // PQ_FUZZ_VERBOSE: the held track's lowered patch over the last edits, at the first meter mismatch (files beside the
  // test: swb3_held_<k>.txt at each change of its hash).
  std::vector<Snapshot> recent;
  bool dumpedNan = false;
  auto dumpHeld = [&] {
    LowerOptions lo;
    lo.library = &library().library();
    lo.devices = &library();
    uint64_t prev = 0;
    if (!recent.empty()) {  // the last document: swb3_last/project.pqd
      auto text = serializeProject(*recent.back(), store.view());
      std::error_code ec;
      std::filesystem::create_directories("swb3_last", ec);
      if (std::FILE* f = text.ok() ? std::fopen("swb3_last/project.pqd", "wb") : nullptr) {
        std::fwrite(text->data(), 1, text->size(), f);
        std::fclose(f);
      }
    }
    for (size_t k = 0; k < recent.size(); ++k) {
      auto lp = lower(*recent[k], lo);
      if (!lp.ok()) {
        std::fprintf(stderr, "recent %zu: lowering failed: %s\n", k, lp.error().message.c_str());
        continue;
      }
      for (size_t t = 0; t < lp->trackIds.size(); ++t)
        if (lp->trackIds[t] == h.track) {
          const uint64_t hash = lp->patches[t]->hash;
          std::fprintf(stderr, "recent %zu: held patch hash %016llx, %zu graph tracks\n", k,
                       static_cast<unsigned long long>(hash), lp->trackIds.size());
          if (hash != prev) {
            const std::string name = "swb3_held_" + std::to_string(k) + ".txt";
            if (std::FILE* f = std::fopen(name.c_str(), "wb")) {
              const std::string text = patchText(*lp->patches[t]);
              std::fwrite(text.data(), 1, text.size(), f);
              std::fclose(f);
            }
          }
          prev = hash;
        }
    }
  };

  // The held track's meter, both links, every block; the master's steps and the blocks a click check applies to.
  uint64_t levelMismatches = 0, heldAudible = 0, lastQuiet = 0;  // lastQuiet: last block with an edit / compile
  std::string firstMismatch;
  std::vector<float> steps;
  std::vector<uint64_t> candidates;  // blocks where a JIT image (only) became current
  uint64_t jitSeen = 0, compilesSeen = L.compilesPublished();
  std::vector<Step> over;  // steps over the bound: judged by a replay at the end
  auto evaluateClicks = [&](bool all) {
    while (!candidates.empty() && (all || candidates.front() + 18 <= block)) {
      const uint64_t k = candidates.front();
      candidates.erase(candidates.begin());
      if (k < 16 || k + 18 > steps.size()) continue;
      ++rep.swapsChecked;
      if (const Step s = stepAt(steps, k); overBound(s)) over.push_back(s);
    }
  };
  auto runBlock = [&] {
    if (tiered != nullptr) {  // a JIT image published since the last block becomes current in this one (or the next)
      const app::JitStats js = L.jitStats();
      const uint64_t n = js.published + js.refined;
      if (n != jitSeen && block >= lastQuiet + 16) candidates.push_back(block);
      jitSeen = n;
    }
    if (const uint64_t c = L.compilesPublished(); c != compilesSeen) {
      compilesSeen = c;
      lastQuiet = block;
      std::erase_if(candidates, [&](uint64_t k) { return k + 2 > block; });  // a compile publish in that swap's window
    }
    log.look(block, L);
    steps.push_back(outL.run(dl, "live"));
    log.played(block, L.engine().program()->stats());
    (void)outR.run(dr, "reference");
    const engine::BusLevel a = L.readTrackLevel(h.track), b = R.readTrackLevel(h.track);
    REQUIRE(b.channels > 0);
    if (verbose && !sameLevel(a, b) && levelMismatches == 0) dumpHeld();
    if (!sameLevel(a, b) && levelMismatches++ == 0)
      firstMismatch = "block " + std::to_string(block) + " after op '" + fuzzer.lastOp() + "' (step " +
                      std::to_string(fuzzer.steps()) + "): live peak " + std::to_string(a.peak[0]) + " ms " +
                      std::to_string(a.meanSquare[0]) + ", reference peak " + std::to_string(b.peak[0]) + " ms " +
                      std::to_string(b.meanSquare[0]);
    heldAudible += b.peak[0] > 1e-3f ? 1u : 0u;
    if (verbose && outL.nonFinite > 0 && !dumpedNan) {  // the document playing: swb3_nan/project.pqd beside the test
      dumpedNan = true;
      auto text = serializeProject(*store.current(), store.view());
      std::error_code ec;
      std::filesystem::create_directories("swb3_nan", ec);
      if (std::FILE* f = text.ok() ? std::fopen("swb3_nan/project.pqd", "wb") : nullptr) {
        std::fwrite(text->data(), 1, text->size(), f);
        std::fclose(f);
      }
    }
    if (verbose)
      std::fprintf(stderr, "block %llu: compiles %llu, op '%s', held ms live %.9g ref %.9g, non-finite %llu%s\n",
                   static_cast<unsigned long long>(block), static_cast<unsigned long long>(L.compilesPublished()),
                   fuzzer.lastOp().c_str(), a.meanSquare[0], b.meanSquare[0],
                   static_cast<unsigned long long>(outL.nonFinite), sameLevel(a, b) ? "" : "  MISMATCH");
    ++block;
    if (block % 8 == 0) {
      (void)L.playhead();
      (void)R.playhead();
    }
    evaluateClicks(false);
  };

  for (uint32_t round = 0; round < rounds; ++round) {
    for (uint32_t b = 0; b < burstBlocks; ++b) {
      if (rng.chance(30)) {
        fuzzer.step();
        if (verbose) {
          recent.push_back(store.current());
          if (recent.size() > 16) recent.erase(recent.begin());
        }
        ++rep.edits;
        lastQuiet = block;
        std::erase_if(candidates, [&](uint64_t k) { return k + 2 > block; });
      }
      if (rng.chance(3)) L.flush();
      runBlock();
    }
    // The quiet spell: no edit until the JIT has delivered every image wanted and no unit plays a quick-tier image.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
    for (;;) {
      runBlock();
      if (block % 16 == 0) {
        const bool settled = tiered == nullptr ? (L.flush(), true) : L.waitForJit(0.0) && L.quickTierUnits() == 0;
        if (settled) break;
        if (std::chrono::steady_clock::now() >= deadline) {  // (not fatal: the projects after this one are still tested)
          FAIL_CHECK("the JIT did not settle in 180 s: " << L.jitStateText());
          break;
        }
      }
      std::this_thread::sleep_for(std::chrono::microseconds(500));
    }
    for (int k = 0; k < 64; ++k) runBlock();  // the last images become current and play
    if (tiered != nullptr) CHECK(L.quickTierUnits() == 0);
    ++rep.rounds;
  }
  evaluateClicks(true);
  store.unsubscribe(sub);
  rep.applied = fuzzer.applied;
  rep.jit = L.jitStats();
  outL.require();
  outR.require();
  {
    INFO(firstMismatch);
    CHECK(levelMismatches == 0);
  }
  {
    std::string clicks;
    if (!over.empty()) {
      std::vector<std::vector<float>> replays;
      for (const Step& s : over) {
        std::string text = "block " + std::to_string(s.block) + ": step " + std::to_string(s.at) + " around " +
                           std::to_string(s.around);
        if (songMakes(s, log, h.snap, projectDir, over.back().block + 18, replays, text)) {
          ++rep.songSteps;
          MESSAGE("the song's own step at a JIT swap: " << text);
        } else {
          clicks += text + "\n";
        }
      }
    }
    INFO(clicks);
    CHECK(clicks.empty());
  }
  CHECK(heldAudible > block / 2);  // the held track sounds: its check is not vacuous
  if (tiered != nullptr) {
    CHECK(rep.jit.errors == 0);
    CHECK(rep.jit.refineErrors == 0);
  }
  MESSAGE("seed " << seed << ": " << rep.edits << " edits (" << rep.applied << " applied), " << block << " blocks, "
                  << L.compilesPublished() << " compiles published, JIT " << rep.jit.published << " published ("
                  << rep.jit.firstImages << " quick-tier first images, " << rep.jit.refined << " refined, "
                  << rep.jit.refineStale << " refinements stale, " << rep.jit.superseded << " parked first images superseded), " << rep.swapsChecked << " JIT swaps click-checked (" << rep.songSteps
                  << " steps the song's own), "
                  << L.engine().stats().nonFiniteBlocks << " blocks with non-finite output zeroed");
  return rep;
}

// ---- the storms ----------------------------------------------------------------------------------------------------

void stormRun(uint64_t seed, jit::Compiler* tiered, uint32_t events) {
  const std::string what = std::string(tiered != nullptr ? "tiered JIT" : "interpreter");
  INFO("storm seed " << seed << " (" << what << ")");
  const Held h = withHeldTrack(DocumentStore().current());
  DocumentStore store(h.snap);
  store.setDeviceLibrary(&library());
  auto live = makeLink(linkConfig(tiered, true, {}), h.snap);
  ProjectLink& L = *live;
  const ListenerId sub = store.subscribe([&](const StoreEvent& e) { L.onDocumentChange(e); });
  PlayDevice d;
  d.open(L, 48000, 256);
  OutputCheck out;
  fz::Rng rng{seed};
  uint32_t engineBlock = L.config().blockFrames;
  std::string last = "start";
  auto blocks = [&](uint32_t n) {
    for (uint32_t i = 0; i < n; ++i) {
      (void)out.run(d, last.c_str());
      if (out.blocks % 8 == 0) (void)L.playhead();
    }
  };
  auto reopen = [&](uint32_t rate, uint32_t frames) {
    d.dev.close();
    d.open(L, rate, frames);
  };
  auto tick = [&](uint32_t maxBeats) { return static_cast<Ticks>(rng.below(maxBeats * 16)) * (kPpq / 16); };
  L.play(0);
  blocks(32);
  uint32_t engineChanges = 0, restarts = 0;
  for (uint32_t e = 0; e < events; ++e) {
    const uint32_t k = rng.below(100);
    if (k < 14) {
      last = "play";
      L.play(tick(64));
    } else if (k < 24) {
      last = "stop";
      L.stop();
    } else if (k < 30) {
      last = "continue";
      L.continuePlayback();
    } else if (k < 42) {
      last = "locate";
      L.locate(tick(64));
    } else if (k < 52) {  // the transport's loop (tiny ones too: a 1/16 note)
      last = "setLoop";
      const Ticks start = tick(32);
      L.setLoop(views::TransportLoop{start, start + static_cast<Ticks>(1 + rng.below(64)) * (kPpq / 16), rng.chance(70)});
    } else if (k < 58) {  // the document's loop
      last = "SetLoop";
      const Ticks start = tick(32);
      (void)store.dispatch(SetLoop{LoopRegion{start, start + static_cast<Ticks>(1 + rng.below(64)) * (kPpq / 8), rng.chance(70)}});
    } else if (k < 72) {  // a tempo map: steps, ramps, the extremes
      last = "SetTempoMap";
      std::vector<TempoPoint> pts;
      const uint32_t n = 1 + rng.below(3);
      Ticks at = 0;
      for (uint32_t i = 0; i < n; ++i) {
        const uint32_t pick = rng.below(10);
        const double bpm = pick == 0 ? kMinBpm : pick == 1 ? kMaxBpm : 20.0 + rng.unit() * 380.0;
        pts.push_back({at, bpm, rng.chance(50) ? TempoCurve::Linear : TempoCurve::Step});
        at += static_cast<Ticks>(1 + rng.below(8)) * kPpq;
      }
      REQUIRE(store.dispatch(SetTempoMap{pts}).ok());
    } else if (k < 80) {  // another sample rate and / or engine block: the engine is rebuilt (the device closed)
      last = "setEngine";
      static constexpr uint32_t kRates[] = {22050, 32000, 44100, 48000, 88200, 96000};
      static constexpr uint32_t kBlocks[] = {64, 128, 256};
      const uint32_t rate = rng.chance(70) ? kRates[rng.below(6)] : d.rate;
      engineBlock = rng.chance(60) ? kBlocks[rng.below(3)] : engineBlock;
      d.dev.close();
      const Status st = L.setEngine(rate, engineBlock);
      REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
      d.open(L, rate, d.frames);
      ++engineChanges;
    } else if (k < 90) {  // a device restart, maybe with another buffer
      last = "device restart";
      static constexpr uint32_t kFrames[] = {32, 64, 100, 256, 480, 512, 1024};
      reopen(d.rate, rng.chance(50) ? kFrames[rng.below(7)] : d.frames);
      ++restarts;
    } else {  // a structural edit of the held track meanwhile (its unit recompiles at the current rate)
      last = "volume / module";
      if (rng.chance(50)) (void)store.dispatch(SetTrackVolume{h.track, static_cast<float>(rng.unit() * 12.0 - 9.0)});
      else (void)test_blocks::addModule(store, h.track, rng.chance(50) ? "saturator" : "utility");
    }
    blocks(1 + rng.below(12));
  }
  // Calm: 48 kHz, no loop, 120 BPM, playing from the start: the held track sounds again.
  last = "calm";
  REQUIRE(store.dispatch(SetLoop{LoopRegion{0, 4 * kTicksPerWhole, false}}).ok());
  REQUIRE(store.dispatch(SetTempoMap{{{0, 120.0, TempoCurve::Step}}}).ok());
  L.setLoop(views::TransportLoop{0, 4 * kTicksPerWhole, false});
  d.dev.close();
  REQUIRE(L.setEngine(48000, 64).ok());
  d.open(L, 48000, 256);
  L.play(0);
  if (tiered != nullptr) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
    for (;;) {
      blocks(16);
      if (L.waitForJit(0.0) && L.quickTierUnits() == 0) break;
      if (std::chrono::steady_clock::now() >= deadline) FAIL("the JIT did not settle in 180 s: " << L.jitStateText());
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
  }
  L.play(0);
  blocks(8);
  (void)L.readTrackLevel(h.track);  // restart the accumulation
  uint32_t audible = 0;
  for (int b = 0; b < 200; ++b) {
    blocks(1);
    audible += L.readTrackLevel(h.track).peak[0] > 1e-3f ? 1u : 0u;
  }
  store.unsubscribe(sub);
  out.require();
  CHECK(audible > 150);
  CHECK(L.lastError().empty());
  if (tiered != nullptr) {
    const app::JitStats js = L.jitStats();
    CHECK(js.errors == 0);
    CHECK(js.refineErrors == 0);
    CHECK(js.firstImages > 0);  // every engine rebuild compiles again: quick-tier first images, then final ones
    CHECK(js.refined > 0);
    CHECK(L.quickTierUnits() == 0);
    MESSAGE("storm seed " << seed << ": " << out.blocks << " blocks, " << engineChanges << " engine rebuilds, " << restarts
                          << " device restarts; JIT " << js.firstImages << " first images, " << js.refined << " refined");
  }
}

}  // namespace

TEST_CASE("SW.B3 engine fuzz: seeded edits while the empty project plays, interpreter and tiered JIT" *
          doctest::test_suite("slow")) {
  auto compiler = tieredCompiler();
  if (const char* one = std::getenv("PQ_FUZZ_SEED")) {
    const uint64_t seed = std::strtoull(one, nullptr, 10);
    const char* path = std::getenv("PQ_FUZZ_PATH");  // "jit" or "interp": that path only (default: both)
    if (path == nullptr || std::string(path) == "jit") (void)engineFuzz(seed, DocumentStore().current(), {}, compiler.get(), 4, 240, 14);
    if (path == nullptr || std::string(path) == "interp") (void)engineFuzz(seed, DocumentStore().current(), {}, nullptr, 4, 240, 14);
    return;
  }
  uint64_t firsts = 0, refined = 0;
  for (const uint64_t seed : {1ull, 2ull}) {
    const FuzzReport r = engineFuzz(seed, DocumentStore().current(), {}, compiler.get(), 4, 240, 14);
    firsts += r.jit.firstImages;
    refined += r.jit.refined;
    CHECK(r.applied > r.edits / 3);
  }
  // Both tiers happened: quick-tier first images, and their final images swapped in (the refine path).
  CHECK(firsts > 0);
  CHECK(refined > 0);
  const FuzzReport ri = engineFuzz(3, DocumentStore().current(), {}, nullptr, 4, 240, 14);
  CHECK(ri.applied > ri.edits / 3);
}

TEST_CASE("SW.B3 engine fuzz: seeded edits while each of the user's projects plays (tiered JIT)" * doctest::test_suite("slow")) {
  const std::vector<std::string> dirs = pq::test::userProjectDirs();
  if (dirs.empty()) {
    MESSAGE("no user projects (bug_reports/*/project.pqd): skipped");
    return;
  }
  auto compiler = tieredCompiler();
  uint32_t fuzzed = 0, unloadable = 0;
  uint64_t seed = 300;
  const char* only = std::getenv("PQ_FUZZ_ONLY");  // a substring of the project folders to run (seeds as in the full run)
  const char* fixed = std::getenv("PQ_FUZZ_SEED");  // BR22.N: that seed (the numbering moves when a ticket is added)
  for (const std::string& dir : dirs) {
    auto loaded = loadProject(dir);
    if (!loaded.ok()) {  // an older format (no compatibility, CLAUDE.md rule 6)
      ++unloadable;
      continue;
    }
    ++seed;
    if (only != nullptr && dir.find(only) == std::string::npos) continue;
    (void)engineFuzz(fixed != nullptr ? std::strtoull(fixed, nullptr, 10) : seed, loaded->project, dir, compiler.get(), 1, 96, 64);
    ++fuzzed;
  }
  MESSAGE(fuzzed << " user projects fuzzed while playing, " << unloadable << " not loadable");
  CHECK(fuzzed > 0);
}

// BR22.N: the click check itself. A Delay Tap added to the Master while the held note plays: silence for its 0.5 s, then
// the note starts in mid-wave, over the bound. Were a swap there, the replay must call it the song's; a click injected in
// a calm place, or a larger one on top of the song's step, must stay a click.
TEST_CASE("SW.B3 click check: a delay's late entry is the song's step, an injected click is not") {
  const Held h = withHeldTrack(DocumentStore().current());
  DocumentStore store(h.snap);
  store.setDeviceLibrary(&library());
  auto live = makeLink(linkConfig(nullptr, true, {}), h.snap);
  ProjectLink& L = *live;
  EditLog log;
  uint64_t block = 0;
  const ListenerId sub = store.subscribe([&](const StoreEvent& e) {
    log.look(block, L);
    log.edit(block, e);
    L.onDocumentChange(e);
  });
  PlayDevice d;
  d.open(L, 48000, 256);
  L.play(0);
  OutputCheck out;
  std::vector<float> steps;
  auto run = [&](uint32_t n) {
    for (uint32_t k = 0; k < n; ++k, ++block) {
      log.look(block, L);
      steps.push_back(out.run(d, "live"));
      log.played(block, L.engine().program()->stats());
    }
  };
  run(37);
  TrackId master;
  forEachTrack(*store.current(), [&](const Track& t, const Track*) {
    if (t.kind == TrackKind::Master) master = t.id;
  });
  (void)test_blocks::addModule(store, master, "delay_tap");
  run(3);
  L.flush();
  run(160);
  store.unsubscribe(sub);
  out.require();
  std::vector<std::vector<float>> replays{log.replay(h.snap, {}, block)};
  const std::vector<float> replayed = replays[0];
  std::string text;
  uint32_t entries = 0;
  uint64_t entry = 0;
  for (uint64_t k = 60; k + 18 < block; ++k)  // (after the edit: every block taken for a swap's)
    if (const Step s = stepAt(steps, k); overBound(s)) {
      CAPTURE(k);
      CAPTURE(s.at);
      CAPTURE(text);
      CHECK(songMakes(s, log, h.snap, {}, block, replays, text));
      entry = k;  // (the last one: the step is in the block itself)
      ++entries;
    }
  REQUIRE(entries >= 1);  // the late entry is over the bound: the false alarm
  auto injected = [&](uint64_t k, float step) {
    std::vector<float> x = steps;
    x[k] += step;
    const Step s = stepAt(x, k);
    CAPTURE(k);
    CHECK(overBound(s));
    CHECK_FALSE(songMakes(s, log, h.snap, {}, block, replays, text));
  };
  const float loud = steps[entry];
  injected(entry - 30, 0.01f);  // in the silence
  injected(entry + 30, 4.0f * stepAt(steps, entry + 30).around + 0.01f);  // while the note plays: just over the bound
  injected(entry, 4.0f * loud);  // on top of the song's own step (a smaller one there passes, as under the bound of 4)
  MESSAGE("the entry: step " << loud << " at block " << entry << ", replayed " << replayedStep(replayed, entry));
}

TEST_CASE("SW.B3 storms: transport, loops, tempo, sample rate, engine block and device restarts while playing" *
          doctest::test_suite("slow")) {
  auto compiler = tieredCompiler();
  stormRun(11, compiler.get(), 300);
  stormRun(12, nullptr, 300);
}

// SW.J9 found that its bench never refined (no audio thread ran while it waited). The app's path: a device thread
// (the NullDevice's real-time loop), the compile worker (its 20 ms drain of parked images), the JIT workers; the test
// thread plays the UI (a playhead poll per frame), never flush() or waitForJit(). Quick-tier images must be replaced by
// their final images by themselves, at start and after an edit.
TEST_CASE("SW.B3: in the app's path (a running device, the compile worker) quick-tier images are replaced by their final images") {
  auto compiler = tieredCompiler();
  const Held h = withHeldTrack(DocumentStore().current());
  DocumentStore store(h.snap);
  store.setDeviceLibrary(&library());
  LinkConfig c = linkConfig(compiler.get(), true, {});
  c.debounceMs = LinkConfig{}.debounceMs;  // the app's compile timing and hold policy
  c.interpretBudget = LinkConfig{}.interpretBudget;
  auto live = makeLink(c, h.snap);
  ProjectLink& L = *live;
  const ListenerId sub = store.subscribe([&](const StoreEvent& e) { L.onDocumentChange(e); });
  PlayDevice d;
  d.open(L, 48000, 256);
  REQUIRE(d.dev.start().ok());
  L.play(0);
  auto settled = [&](uint64_t firstsBefore, uint64_t refinedBefore) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(120);
    while (std::chrono::steady_clock::now() < deadline) {
      std::this_thread::sleep_for(std::chrono::milliseconds(16));
      (void)L.playhead();
      const app::JitStats js = L.jitStats();
      if (js.firstImages > firstsBefore && js.refined > refinedBefore && L.quickTierUnits() == 0) return true;
    }
    return false;
  };
  CHECK(settled(0, 0));
  const app::JitStats a = L.jitStats();
  (void)test_blocks::addModule(store, h.track, "saturator");  // a structural edit: the held track's unit compiles anew
  CHECK(settled(a.firstImages, a.refined));
  const app::JitStats b = L.jitStats();
  REQUIRE(d.dev.stop().ok());
  store.unsubscribe(sub);
  CHECK(b.errors == 0);
  CHECK(b.refineErrors == 0);
  MESSAGE("app path: " << a.firstImages << " first images, " << a.refined << " refined at start; after the edit "
                       << b.firstImages << " / " << b.refined);
}

// SW.B3 (found by the engine fuzz on a user project, seed 328): a track moved (a reorder keeps every unit's list of track
// INDICES alike, so the partition looked unchanged), then a circuit edit on one track: ProjectCompiler::update compiled
// the edited track's patch into the unit that had run the track previously at that index — the output went silent.
// A reorder is a topology change now (rebuild: unchanged units keep running untouched).
TEST_CASE("SW.B3: a track reorder, then a circuit edit: every track keeps playing (the held track == a link never edited)") {
  for (const bool jit : {false, true}) {
    CAPTURE(jit);
    auto compiler = jit ? tieredCompiler() : nullptr;
    const Held h = withHeldTrack(DocumentStore().current());
    DocumentStore store(h.snap);
    store.setDeviceLibrary(&library());
    auto e = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi, {}, "other");
    REQUIRE(e.ok());
    REQUIRE(store.dispatch(e->command).ok());
    const TrackId other = e->tracks.at(0);
    auto live = makeLink(linkConfig(compiler.get(), false, {}), store.current());
    auto ref = makeLink(linkConfig(nullptr, false, {}), store.current());
    const ListenerId sub = store.subscribe([&](const StoreEvent& ev) { live->onDocumentChange(ev); });
    PlayDevice dl, dr;
    dl.open(*live, 48000, 256);
    dr.open(*ref, 48000, 256);
    live->play(0);
    ref->play(0);
    OutputCheck ol, orf;
    uint32_t mismatches = 0, audible = 0, blocks = 0;
    auto run = [&](uint32_t n) {
      for (uint32_t k = 0; k < n; ++k, ++blocks) {
        (void)ol.run(dl, "live");
        (void)orf.run(dr, "reference");
        const engine::BusLevel a = live->readTrackLevel(h.track), b = ref->readTrackLevel(h.track);
        mismatches += sameLevel(a, b) ? 0u : 1u;
        audible += a.peak[0] > 1e-3f ? 1u : 0u;
      }
    };
    run(16);
    const TrackId held = h.track;
    auto mv = ops::moveTracks(*store.current(), std::span<const TrackId>(&other, 1), {}, held);  // "other" first
    REQUIRE(mv.ok());
    REQUIRE(store.dispatch(mv->command).ok());
    live->flush();
    run(16);
    (void)test_blocks::addModule(store, other, "utility");  // a circuit edit of the moved track
    live->flush();
    if (jit) REQUIRE(live->waitForJit(120.0));
    run(64);
    store.unsubscribe(sub);
    CHECK(mismatches == 0);
    CHECK(audible == blocks);
    ol.require();
  }
}
