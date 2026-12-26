// PF.4: parallel JIT compiles (the BackgroundCompiler pool on one jit::Compiler); PX.5: an image is one object per
// stage code (a stage or pair function; a stage's ramp-mode functions), shared with live or recent code of the same IR. On a generated per-track project
// (tests/engine/project_fixture.h):
//   - the same machine code whatever the number of compile threads: the disk-cache entries written by one worker and
//     by six are the same files, byte for byte (the cache key unchanged);
//   - images of several objects, and the same reloaded from the disk cache, play exactly what the interpreted project
//     plays; none of them needs stack probes;
//   - an edit of one constant compiles only the stage groups it changed, shares the rest with the playing images, and
//     the edited project plays exactly what the interpreter plays.
#include <doctest/doctest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../engine/project_fixture.h"
#include "pq/core/alloc_trap.h"
#include "pq/core/denormal_guard.h"
#include "pq/engine/background_compile.h"
#include "pq/engine/note_list.h"
#include "pq/engine/project_compile.h"
#include "pq/engine/project_program.h"
#include "pq/jit/compiler.h"

namespace eng = pq::engine;
namespace g = pq::graph;
namespace jit = pq::jit;
namespace fs = std::filesystem;

namespace {

const project_fixture::Options kFixture{4, 12, 3, 1};  // 4 FM instruments, 12 effects each

struct TempDir {
  fs::path path;
  explicit TempDir(const char* tag) {
    static std::atomic<uint32_t> n{0};
    path = fs::temp_directory_path() / ("pq_jit_parallel_" + std::string(tag) + "_" +
                                        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "_" +
                                        std::to_string(n++));
    fs::create_directories(path);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
  // name → bytes of every entry (".pqstage": of every stage code, OPT G3)
  std::vector<std::pair<std::string, std::string>> entries(const char* ext = ".pqjit") const {
    std::vector<std::pair<std::string, std::string>> out;
    for (const auto& e : fs::directory_iterator(path))
      if (e.path().extension() == ext) {
        std::ifstream f(e.path(), std::ios::binary);
        out.emplace_back(e.path().filename().string(), std::string(std::istreambuf_iterator<char>(f), {}));
      }
    std::sort(out.begin(), out.end());
    return out;
  }
};

std::unique_ptr<jit::Compiler> compilerWith(const fs::path& dir) {
  jit::CompilerConfig cfg;
  cfg.cache.dir = dir;
  auto c = jit::Compiler::create(cfg);
  REQUIRE(c.ok());
  return std::move(c.value());
}

// What a unit's image is built with, and what the builds reported.
struct Backend {
  jit::Compiler* compiler = nullptr;
  std::mutex m;
  uint32_t images = 0, split = 0, probes = 0, stagesCompiled = 0, stagesShared = 0, keyFallbacks = 0;
  std::vector<jit::CompileStats::Source> sources;
  static pq::Result<std::unique_ptr<eng::ProgramImage>> build(void* self, const g::Schedule& s, uint32_t maxBlock,
                                                              uint32_t groups, const eng::Resources* res) {
    Backend& b = *static_cast<Backend*>(self);
    jit::CompileOptions o;
    o.maxBlockFrames = maxBlock;
    o.maxVoiceGroups = groups;
    o.resources = res;
    jit::CompileStats st;
    auto img = b.compiler->compile(s, o, &st);
    std::lock_guard lock(b.m);
    ++b.images;
    b.split += st.objects >= 2 ? 1u : 0u;
    b.probes += st.stackProbes ? 1u : 0u;
    b.stagesCompiled += st.stagesCompiled;
    b.stagesShared += st.stagesShared;
    b.keyFallbacks += st.keyFallbacks;
    b.sources.push_back(st.source);
    return img;
  }
};

// Track 1's FmSynth `level` constant (0.15 → 0.3): a constant inside the voice code, so a new unit key.
constexpr uint32_t kEditTrack = 1;
void editLevel(project_fixture::Project& p) {
  std::string text = project_fixture::trackText(kEditTrack, kFixture.effects);
  const size_t at = text.find("level: 0.15");
  REQUIRE(at != std::string::npos);
  text.replace(at, 11, "level: 0.3");
  const g::Patch* tp = project_fixture::parseInto(p, text, "track_edit.pqp", nullptr);
  REQUIRE(tp != nullptr);
  p.graph.tracks[kEditTrack].patch = tp;
}

eng::ProjectCompileOptions compileOptions(Backend* backend) {
  eng::ProjectCompileOptions co;
  co.sampleRate = 48000.0;
  co.maxBlockFrames = 64;
  co.voice.maxVoices = 8;
  if (backend != nullptr) co.backend = {&Backend::build, backend};
  return co;
}

// The fixture (`edit` applied) played for a while; `backend` null: interpreted.
std::vector<float> render(Backend* backend, void (*edit)(project_fixture::Project&) = nullptr) {
  auto proj = project_fixture::makeProject(kFixture);
  REQUIRE(proj != nullptr);
  if (edit != nullptr) edit(*proj);
  eng::ProjectCompiler compiler(compileOptions(backend));
  auto b = compiler.build(proj->graph);
  REQUIRE_MESSAGE(b.ok(), (b.ok() ? "" : b.error().message));
  std::vector<std::unique_ptr<eng::NoteListSource>> notes;
  eng::ProjectConfig pc;
  pc.sampleRate = 48000.0;
  pc.maxBlockFrames = 64;
  for (uint32_t k = 0; k < kFixture.numTracks; ++k) {
    const float hz = 110.0f * (1.0f + 0.25f * static_cast<float>(k));
    notes.push_back(std::make_unique<eng::NoteListSource>(
        std::vector<eng::TimedNote>{{0, 6000, hz, 0.8f, 0.5f}, {2400, 8000, hz * 1.5f, 0.6f, 0.5f}}));
    pc.eventSources.push_back(notes.back()->source());
  }
  auto prog = eng::ProjectProgram::create(pc, b.value().layout);
  REQUIRE(prog.ok());
  for (uint32_t u = 0; u < b.value().images.size(); ++u) REQUIRE(prog.value()->publish(u, std::move(b.value().images[u])).ok());
  std::vector<float> out, l(64), r(64);
  float* outs[2] = {l.data(), r.data()};
  uint64_t rt = 0;
  for (int64_t t = 0; t < 12000; t += 64) {
    eng::AudioBlock ab;
    ab.out = outs;
    ab.numOut = 2;
    ab.frames = 64;
    ab.frameTime = t;
    rt += pq::alloc_trap::countRtViolations([&] {
      pq::DenormalGuard dg;
      prog.value()->process(ab);
    });
    out.insert(out.end(), l.begin(), l.end());
    out.insert(out.end(), r.begin(), r.end());
  }
  CHECK(rt == 0);
  prog.value()->collect();
  return out;
}

bool sameBits(const std::vector<float>& a, const std::vector<float>& b) {
  return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(float)) == 0;
}

// Every unit of the fixture through a BackgroundCompiler of `threads` workers (final images, no quick ones).
void compileAll(jit::Compiler& c, uint32_t threads, uint32_t& built) {
  auto proj = project_fixture::makeProject(kFixture);
  REQUIRE(proj != nullptr);
  eng::ProjectCompileOptions co;
  co.sampleRate = 48000.0;
  co.maxBlockFrames = 64;
  co.voice.maxVoices = 8;
  eng::ProjectCompiler units(co);  // interpreted: the schedules
  REQUIRE(units.build(proj->graph).ok());
  struct Ctx {
    std::mutex m;
    std::vector<std::unique_ptr<eng::ProgramImage>> keep;
    uint32_t failed = 0;
  } ctx;
  eng::BackgroundCompilerConfig bc;
  bc.backend.fn = [](void* user, const g::Schedule& s, uint32_t maxBlock, uint32_t groups,
                     const eng::Resources* res) -> pq::Result<std::unique_ptr<eng::ProgramImage>> {
    jit::CompileOptions o;
    o.maxBlockFrames = maxBlock;
    o.maxVoiceGroups = groups;
    o.resources = res;
    return static_cast<jit::Compiler*>(user)->compile(s, o);
  };
  bc.backend.user = &c;
  bc.threads = threads;
  bc.user = &ctx;
  bc.deliver = [](void* user, const eng::BackgroundJob&, pq::Result<std::unique_ptr<eng::ProgramImage>> img) {
    Ctx& x = *static_cast<Ctx*>(user);
    std::lock_guard lock(x.m);
    if (img.ok()) x.keep.push_back(std::move(img.value()));
    else ++x.failed;
  };
  std::vector<eng::BackgroundJob> jobs;
  for (uint32_t u = 0; u < units.numUnits(); ++u) {
    eng::BackgroundJob j;
    j.schedule = units.unit(u).schedule;
    j.maxBlockFrames = 64;
    j.maxVoiceGroups = units.imageVoiceGroups(u);
    jobs.push_back(std::move(j));
  }
  {
    eng::BackgroundCompiler worker(bc);
    REQUIRE(worker.threads() == threads);
    worker.want(std::move(jobs));
    REQUIRE(worker.waitIdle(300.0));
  }
  CHECK(ctx.failed == 0);
  built = static_cast<uint32_t>(ctx.keep.size());
}

}  // namespace

TEST_CASE("PF.4: the same machine code with 1 and 6 compile threads (disk entries byte for byte, split units included)") {
  TempDir one("t1"), six("t6");
  auto a = compilerWith(one.path), b = compilerWith(six.path);
  uint32_t builtA = 0, builtB = 0;
  compileAll(*a, 1, builtA);
  compileAll(*b, 6, builtB);
  CHECK(builtA == builtB);
  const auto ea = one.entries(), eb = six.entries();
  REQUIRE(!ea.empty());
  CHECK(ea.size() == a->counters().compiles);  // one entry per LLVM compile: units of one code compile once
  REQUIRE(ea.size() == eb.size());
  for (size_t k = 0; k < ea.size(); ++k) {
    CAPTURE(ea[k].first);
    CHECK(ea[k].first == eb[k].first);  // the same keys …
    CHECK(ea[k].second == eb[k].second);  // … and the same bytes
  }
  CHECK(a->counters().compiles == b->counters().compiles);
  const auto sa = one.entries(".pqstage"), sb = six.entries(".pqstage");  // the machine code itself
  REQUIRE(!sa.empty());
  REQUIRE(sa.size() == sb.size());
  for (size_t k = 0; k < sa.size(); ++k) {
    CAPTURE(sa[k].first);
    CHECK(sa[k].first == sb[k].first);
    CHECK(sa[k].second == sb[k].second);
  }
}

TEST_CASE("PF.4: images of several objects, also from the disk cache, play exactly what the interpreter plays; no stack probes") {
  const std::vector<float> reference = render(nullptr);
  float peak = 0.0f;
  for (float v : reference) peak = std::max(peak, std::fabs(v));
  REQUIRE(peak > 0.01f);  // something plays
  TempDir dir("split");
  {
    auto c = compilerWith(dir.path);
    Backend fresh;
    fresh.compiler = c.get();
    CHECK(sameBits(render(&fresh), reference));
    CHECK(fresh.split >= 1);  // some unit has several stage objects
    CHECK(fresh.split < fresh.images);  // and some has one (the master)
    CHECK(fresh.probes == 0);
    MESSAGE("fixture: " << fresh.images << " unit images, " << fresh.split << " of several objects");
  }
  auto c = compilerWith(dir.path);  // a new process, as far as the cache is concerned: every image from disk
  Backend disk;
  disk.compiler = c.get();
  CHECK(sameBits(render(&disk), reference));
  CHECK(c->counters().compiles == 0);
  CHECK(std::count(disk.sources.begin(), disk.sources.end(), jit::CompileStats::Source::Disk) >= 1);
  CHECK(disk.split >= 1);  // their entries hold every object
}

TEST_CASE("PX.5: an edit compiles only the stage functions it changed; the edited project plays what the interpreter plays") {
  const std::vector<float> reference = render(nullptr, &editLevel);
  auto c = compilerWith({});
  Backend be;
  be.compiler = c.get();
  {
    // The unedited project's JIT images; gone before the edited project compiles, as in the app (an edit swaps the
    // unit to an interpreted image first): their stage code is kept by the compiler's recently-used set.
    auto proj = project_fixture::makeProject(kFixture);
    REQUIRE(proj != nullptr);
    eng::ProjectCompiler playing(compileOptions(&be));
    REQUIRE(playing.build(proj->graph).ok());
  }
  REQUIRE(be.stagesCompiled > 0);
  const uint64_t unitCompiles = c->counters().compiles;
  const uint64_t stageCompiles = c->counters().stageCompiles;
  Backend edited;
  edited.compiler = c.get();
  CHECK(sameBits(render(&edited, &editLevel), reference));
  CHECK(c->counters().compiles == unitCompiles + edited.images);  // every unit's image is built again …
  // … but LLVM runs only for the edited track's stage groups that hold the constant (its voice code).
  const uint64_t compiledNow = c->counters().stageCompiles - stageCompiles;
  CHECK(compiledNow >= 1);
  CHECK(edited.stagesCompiled == compiledNow);
  CHECK(compiledNow * 4 < be.stagesCompiled);
  CHECK(edited.stagesShared >= be.stagesCompiled - compiledNow);
  CHECK(edited.probes == 0);
  CHECK(be.keyFallbacks + edited.keyFallbacks == 0);  // SW.J6: every stage code keyed by its IR walk (ir_key.h), none by bitcode
  MESSAGE("edit: " << compiledNow << " stage groups compiled, " << edited.stagesShared << " shared (the unedited project compiled "
                   << be.stagesCompiled << ")");
}

namespace {

// PX.7: one unit's final image, built from the fixture with track `track`'s text replaced by `text`.
struct UnitImage {
  std::unique_ptr<eng::ProgramImage> image;
  jit::CompileStats stats;
};
UnitImage unitImage(jit::Compiler& c, const project_fixture::Options& fo, uint32_t track, const std::string& text) {
  auto proj = project_fixture::makeProject(fo);
  REQUIRE(proj != nullptr);
  const g::Patch* tp = project_fixture::parseInto(*proj, text, "track_px7.pqp", nullptr);
  REQUIRE(tp != nullptr);
  proj->graph.tracks[track].patch = tp;
  eng::ProjectCompiler units(compileOptions(nullptr));  // interpreted: the schedules
  REQUIRE(units.build(proj->graph).ok());
  const uint32_t u = units.partition().unitOf[track];
  jit::CompileOptions o;
  o.maxBlockFrames = 64;
  o.maxVoiceGroups = units.imageVoiceGroups(u);
  UnitImage out;
  auto img = c.compile(*units.unit(u).schedule, o, &out.stats);
  REQUIRE(img.ok());
  out.image = std::move(img.value());
  return out;
}

}  // namespace

TEST_CASE("PX.7: a split global stage: an effect edit compiles only its part; an op added at the end of the chain keeps the parts before it") {
  // One track with a long effect chain: its global stage is cut into part functions, each a stage code of its own.
  const project_fixture::Options fo{2, 28, -1, -1};
  constexpr uint32_t kTrack = 1;
  const std::string base = project_fixture::trackText(kTrack, fo.effects);
  auto c = compilerWith({});
  const UnitImage playing = unitImage(*c, fo, kTrack, base);  // alive while the edits compile (as in the app's edit)
  const uint32_t codes = playing.stats.stagesCompiled + playing.stats.stagesShared;
  CHECK(playing.stats.objects >= 6);  // voice code, stage function, its parts (and their ramp-mode copies)
  CHECK(!playing.stats.stackProbes);

  // A constant of an effect in the middle of the chain (e7 of track 1: a Drive's drive) changes only the part that holds
  // it and the stage function that calls the parts by key.
  std::string knob = base;
  const size_t at = knob.find("drive: ", knob.find("  e7 = Drive("));
  REQUIRE(at != std::string::npos);
  knob.replace(at + 7, knob.find(',', at) - at - 7, "2.71");
  const UnitImage edited = unitImage(*c, fo, kTrack, knob);
  CHECK(edited.stats.source == jit::CompileStats::Source::Compiled);
  CHECK(edited.stats.stagesCompiled >= 1);
  CHECK(edited.stats.stagesCompiled <= 3);  // the part, the stage function (and the part's ramp-mode copies)
  CHECK(edited.stats.stagesShared + 3 >= codes);

  // A layout move: an op added at the end of the chain (`y = f * vol * 0.9`) adds a buffer and moves the buffer tail
  // (meter words, solve / call / memo scratch), the ramp buffers and the codegen's pointer-table slots. The parts
  // address those relative to their stage function's record, so the parts before the edit keep their keys.
  std::string eq = base;
  const size_t v = eq.find(" * vol\n");
  REQUIRE(v != std::string::npos);
  eq.replace(v, 7, " * vol * 0.9\n");
  const UnitImage moved = unitImage(*c, fo, kTrack, eq);
  CHECK(moved.stats.source == jit::CompileStats::Source::Compiled);
  CHECK(moved.stats.stagesShared >= 3);
  CHECK(moved.stats.stagesCompiled * 2 < moved.stats.stagesCompiled + moved.stats.stagesShared);
  // An effect added to the chain moves the buffers and params before every part (the scheduler puts its LFO and param
  // patterns in the stage before the voices). SW.J6: every function addresses them relative to its record (a stage's
  // buffers are its own, its params and other stages' buffers through fields of their own), so the voice code and the
  // parts before the new effect keep their keys (before SW.J6: 8 of 8 compiled).
  const UnitImage added = unitImage(*c, fo, kTrack, project_fixture::trackText(kTrack, fo.effects + 1));
  CHECK(added.stats.source == jit::CompileStats::Source::Compiled);
  CHECK(added.stats.stagesShared >= 3);
  MESSAGE("parts: " << codes << " stage codes; effect constant: " << edited.stats.stagesCompiled << " compiled, "
                    << edited.stats.stagesShared << " shared; equation at the end: " << moved.stats.stagesCompiled
                    << " compiled, " << moved.stats.stagesShared << " shared; effect added: " << added.stats.stagesCompiled
                    << " compiled, " << added.stats.stagesShared << " shared");
}
