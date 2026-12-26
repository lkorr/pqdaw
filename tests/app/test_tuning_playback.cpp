// T2.6-fix1: the tuning signal in project playback — doc::lower emits a tuning node (tuning_hz + tune_voices) per
// MIDI track that follows a main tuning with a linear form, its params and automation lanes reach the node through
// project param slots, and ProjectLink owns the tables (Resources::tunings) and resolves the notes' static Hz with
// doc::resolveTrackPitches. Criteria: an automated 5L2s generator crossing a region boundary (golden + measured
// pitch), a live generator / reference change heard at the next block with no compile, and unmodulated projects
// rendering bit-identically to static pitches (the T3.17 playback golden).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../golden/golden_audio.h"
#include "../support/note_edits.h"
#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/core/denormal_guard.h"
#include "pq/core/rt_scope.h"
#include "pq/document/instrument_groups.h"
#include "pq/document/edit_notes.h"
#include "pq/document/lower.h"
#include "pq/document/pitch_resolve.h"
#include "pq/document/serialize.h"
#include "pq/engine/wav_file.h"
#include "pq/tuning/mos_tuning.h"
#include "pq/tuning/scala.h"

using namespace pq;
using namespace pq::doc;
using pq::app::LinkConfig;
using pq::app::ProjectLink;

namespace {

namespace fs = std::filesystem;

constexpr uint32_t kBlock = 64;
constexpr double kRate = 48000.0;

std::unique_ptr<ProjectLink> makeLink(const Snapshot& s) {
  LinkConfig c;
  c.compileThread = false;
  c.sleepAfterMs = 0.0f;
  auto l = ProjectLink::create(c, s);
  REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
  return std::move(l.value());
}

golden::Channels render(ProjectLink& link, double seconds) {
  engine::BufferSink sink;
  auto st = link.renderOffline(0, static_cast<uint64_t>(std::llround(seconds * kRate)), sink);
  REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
  return sink.channels;
}

bool updateGoldens() {
  const char* v = std::getenv("PQ_UPDATE_GOLDENS");
  return v != nullptr && *v != '\0' && *v != '0';
}

fs::path fixtureDir(const char* name) { return fs::path(PQ_TEST_DATA_DIR) / "app" / "fixtures" / name; }

// Drives a link's engine block by block like a device (RtScope: the trap fails the test on an allocation).
struct Driver {
  ProjectLink& link;
  int64_t time = 0;
  std::vector<float> l = std::vector<float>(kBlock), r = std::vector<float>(kBlock);
  golden::Channels out = golden::Channels(2);
  void run(uint32_t blocks) {
    for (uint32_t b = 0; b < blocks; ++b) {
      float* ch[2] = {l.data(), r.data()};
      {
        RtScope rt;
        DenormalGuard dg;
        link.engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time});
      }
      time += kBlock;
      out[0].insert(out[0].end(), l.begin(), l.end());
      out[1].insert(out[1].end(), r.begin(), r.end());
    }
  }
};

double maxDiff(const golden::Channels& a, const golden::Channels& b, size_t from = 0, size_t to = SIZE_MAX) {
  REQUIRE(a.size() == b.size());
  double m = 0.0;
  for (size_t c = 0; c < a.size(); ++c) {
    REQUIRE(a[c].size() == b[c].size());
    for (size_t i = from; i < std::min(to, a[c].size()); ++i)
      m = std::max(m, static_cast<double>(std::fabs(a[c][i] - b[c][i])));
  }
  return m;
}

const LoweredPatch* patchOf(const LoweredProject& lp, TrackId id) {
  for (size_t i = 0; i < lp.trackIds.size(); ++i)
    if (lp.trackIds[i] == id) return lp.patches[i].get();
  return nullptr;
}

// T3.17-fix2: the lowering builds IR, not text. One tuning_hz node of a lowered patch, read back from the IR: its
// table and node-number constants and what drives its generator / period / stretch / reference inputs ("0" for the
// constant 0 an EDO's generator and stretch read, else the param's name).
struct TuningNodeIr {
  int table = -1, node = -1;
  std::string generator, period, stretch, reference;
};
std::vector<TuningNodeIr> tuningNodes(const LoweredPatch* lp) {
  std::vector<TuningNodeIr> out;
  if (lp == nullptr) return out;
  const graph::Patch& p = lp->patch;
  auto driver = [&](graph::NodeIndex n, uint16_t input) -> graph::NodeIndex {
    for (const graph::Wire& w : p.wires())
      if (w.to.node == n && w.to.port == input) return w.from.node;
    return graph::kNone;
  };
  auto text = [&](graph::NodeIndex d) -> std::string {
    if (d == graph::kNone) return "?";
    if (p.node(d).kind == graph::NodeKind::Const) return std::to_string(static_cast<int>(p.constant(d).value()));
    return p.nodeName(d);
  };
  for (graph::NodeIndex n = 0; n < p.nodeCount(); ++n) {
    if (p.node(n).kind != graph::NodeKind::Atom || p.node(n).atom != graph::atomId("tuning_hz")) continue;
    TuningNodeIr t;
    t.table = std::stoi(text(driver(n, 8)));
    t.node = std::stoi(text(driver(n, 10)));
    t.generator = text(driver(n, 4));
    t.period = text(driver(n, 5));
    t.stretch = text(driver(n, 6));
    t.reference = text(driver(n, 7));
    out.push_back(t);
  }
  return out;
}
bool hasAtom(const LoweredPatch* lp, const char* name) {
  for (graph::NodeIndex n = 0; n < lp->patch.nodeCount(); ++n)
    if (lp->patch.node(n).kind == graph::NodeKind::Atom && lp->patch.node(n).atom == graph::atomId(name)) return true;
  return false;
}

const LoweredParam* paramOf(const LoweredProject& lp, const std::string& key) {
  for (const LoweredParam& p : lp.params)
    if (p.key == key) return &p;
  return nullptr;
}

std::string tuningKey(TuningId t, const char* name) { return "tuning:" + std::to_string(t.value) + ":" + name; }

// ---- The automation fixture -------------------------------------------------------------------------------------
//   tuning   5L2s (MOS, n = 7, period 1200 c, generator 700 c)
//   Glide    MIDI in 5L2s: one Degree note from 0 to 2.5 s; a lane on the 5L2s generator 700 c → 740 c over bar 1
//            (0 → 2 s, linear), then held: it crosses the constant-order interval boundary 3\5 = 720 c at 1 s
// 120 BPM 4/4 (a bar is 2 s). The degree is the first one whose chain step changes at 720 c (its slope dc/dg; it
// also jumps there, as buildMOSScale says).

constexpr double kGenFrom = 700.0, kGenTo = 740.0, kCrossing = 720.0;

pq::tuning::MosParams glideMos(double g) {
  pq::tuning::MosParams m;
  m.n = 7;
  m.period = 1200.0;
  m.generator = g;
  return m;
}

double degreeCents(double g, int32_t degree) {
  auto m = pq::tuning::Mos::make(glideMos(g));
  REQUIRE(m.ok());
  return m.value().centsOf(degree, 0);
}

int32_t crossingDegree() {
  for (int32_t d = 1; d < 7; ++d) {
    const double below = (degreeCents(718.0, d) - degreeCents(702.0, d)) / 16.0;
    const double above = (degreeCents(738.0, d) - degreeCents(722.0, d)) / 16.0;
    if (std::fabs(below - above) > 0.5) return d;
  }
  FAIL("no degree changes its chain step at 720 c");
  return 0;
}

struct GlideFixture {
  DocumentStore store{playback_fixture::unwiredDefaultProject()};  // TX.all-free: the committed file's ids
  TrackId master, glide;
  TuningId t;
  ClipId clipId;
  int32_t degree = 0;

  GlideFixture() {
    IdSource& ids = store.ids();
    master = store.current()->master->id;
    glide = ids.track();
    t = ids.tuning();
    degree = crossingDegree();
    Batch b{"tuning automation fixture", {}};
    TuningSlot s{t, "5L2s", Colour{0xAA4422}, {}};
    s.def.system = glideMos(kGenFrom);
    b.commands.push_back(AddTuning{s});
    b.commands.push_back(AddTrack{playback_fixture::track(glide, TrackKind::Midi, "Glide"), {}, kAppend});
    b.commands.push_back(SetTrackTuning{glide, TuningAssignment::mainTuning(t)});
    std::vector<Note> notes{playback_fixture::note(ids, 0, 5 * kPpq, degree, 0, 110.0f)};
    ClipPtr c = playback_fixture::clip(ids, 0, 2 * kTicksPerWhole, notes, "Glide");
    clipId = c->id;
    b.commands.push_back(AddClip{glide, c});
    AutomationLane lane;
    lane.id = ids.lane();
    lane.param = ParamRef::tuning(ParamKind::MosGenerator, t);
    lane.points = {{0, static_cast<float>(kGenFrom), 0.0f, ids.breakpoint()},
                   {kTicksPerWhole, static_cast<float>(kGenTo), 0.0f, ids.breakpoint()}};
    b.commands.push_back(AddAutomationLane{glide, std::make_shared<const AutomationLane>(lane)});
    // T4.1 / GU.11: the default instrument group (the committed fixture is saved by this version).
    (void)playback_fixture::instrument(b, ids, glide, ids.device());
    const Status st = store.dispatch(b);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    playback_fixture::wireSeries(store);  // TX.all-free: wired in series
  }
  const Snapshot& snap() const { return store.current(); }
};

// The generator the lane gives at time t (seconds).
double generatorAt(double t) { return kGenFrom + (kGenTo - kGenFrom) * std::clamp(t / 2.0, 0.0, 1.0); }

struct Cycle {
  double t;   // seconds (the cycle's middle)
  double hz;
};

// Upward zero crossings (linearly interpolated) → one frequency per cycle.
std::vector<Cycle> cycles(const std::vector<float>& x) {
  std::vector<double> at;
  for (size_t i = 1; i < x.size(); ++i)
    if (x[i - 1] < 0.0f && x[i] >= 0.0f)
      at.push_back(static_cast<double>(i - 1) + static_cast<double>(x[i - 1]) / static_cast<double>(x[i - 1] - x[i]));
  std::vector<Cycle> out;
  for (size_t i = 1; i < at.size(); ++i) out.push_back({(at[i] + at[i - 1]) / 2.0 / kRate, kRate / (at[i] - at[i - 1])});
  return out;
}

}  // namespace

TEST_CASE("tuning lowering: tracks following a main tuning signal get a tuning node and its params") {
  auto lib = app::loadDeviceLibrary();
  REQUIRE_MESSAGE(lib.ok(), (lib.ok() ? std::string() : lib.error().message));
  playback_fixture::Fixture f;
  LowerOptions lo;
  lo.library = &(*lib)->library();
  uint32_t nextSlot = 0;
  lo.slotOf = [&](TrackId) { return nextSlot++; };
  std::vector<std::pair<TuningId, TuningDef>> asked;
  lo.tuningTableOf = [&](TuningId id, const TuningDef& def) {
    asked.emplace_back(id, def);
    return id == f.tMos ? (def.mos()->n == 7 ? 5u : 6u) : 3u;
  };
  auto low = lower(*f.snap(), lo);
  REQUIRE_MESSAGE(low.ok(), (low.ok() ? std::string() : low.error().message));
  const LoweredProject& lp = low.value();
  const TuningId t12 = f.snap()->tunings->front()->id;  // the default 12-EDO: Muted inherits it
  // MIDI tracks: Lead (31-EDO), Mos (5L2s), Muted (12-EDO, the first main tuning). Groups / returns / master: none.
  const auto leadNodes = tuningNodes(patchOf(lp, f.lead)), mosNodes = tuningNodes(patchOf(lp, f.mos));
  REQUIRE(leadNodes.size() == 1);  // 31-EDO: generator and stretch are the constant 0
  CHECK(leadNodes[0].table == 3);
  CHECK(leadNodes[0].node == 1);
  CHECK(leadNodes[0].generator == "0");
  CHECK(leadNodes[0].period == "tper1");
  CHECK(leadNodes[0].stretch == "0");
  CHECK(leadNodes[0].reference == "tref1");
  REQUIRE(mosNodes.size() == 1);  // 5L2s: every continuous value a param
  CHECK(mosNodes[0].table == 5);
  CHECK(mosNodes[0].node == 1);
  CHECK(mosNodes[0].generator == "tgen1");
  CHECK(mosNodes[0].period == "tper1");
  CHECK(mosNodes[0].stretch == "tst1");
  CHECK(mosNodes[0].reference == "tref1");
  CHECK(tuningNodes(patchOf(lp, f.muted)).size() == 1);
  CHECK(hasAtom(patchOf(lp, f.muted), "tune_voices"));
  CHECK(tuningNodes(patchOf(lp, f.grp)).empty());
  CHECK(tuningNodes(patchOf(lp, f.echo)).empty());
  CHECK(asked.size() == 3);
  // Params: one key per tuning param, current values in the document's units; the refs automation lanes target.
  REQUIRE(paramOf(lp, tuningKey(f.t31, "reference")) != nullptr);
  CHECK(paramOf(lp, tuningKey(f.t31, "reference"))->value == static_cast<float>(pq::tuning::kDefaultReferenceHz));
  CHECK(paramOf(lp, tuningKey(f.t31, "equave"))->value == 1200.0f);
  CHECK(paramOf(lp, tuningKey(f.t31, "equave"))->name == "tper1");
  CHECK(paramOf(lp, tuningKey(f.tMos, "generator"))->value == 705.0f);
  CHECK(paramOf(lp, tuningKey(f.tMos, "generator"))->ref == ParamRef::tuning(ParamKind::MosGenerator, f.tMos));
  CHECK(paramOf(lp, tuningKey(f.tMos, "period"))->value == 1200.0f);
  CHECK(paramOf(lp, tuningKey(f.tMos, "stretch"))->value == 0.0f);
  CHECK(paramOf(lp, tuningKey(t12, "equave")) != nullptr);
  CHECK(paramOf(lp, tuningKey(f.tMos, "equave")) == nullptr);  // not a MOS param
  CHECK(paramKey(ParamRef::tuning(ParamKind::MosGenerator, f.tMos)) == tuningKey(f.tMos, "generator"));
  CHECK(lowerParams(*f.snap(), true, &(*lib)->library()).size() == lp.params.size());
  CHECK(lowerParams(*f.snap(), false, &(*lib)->library()).size() < lp.params.size());  // without tuning nodes (lower() without tuningTableOf)

  // A continuous tuning change is a param: no patch text changes.
  REQUIRE(f.store.dispatch(SetTuningParam{f.tMos, ParamKind::MosGenerator, 690.0}).ok());
  REQUIRE(f.store.dispatch(SetTuningParam{f.t31, ParamKind::TuningReference, 300.0}).ok());
  auto again = lower(*f.snap(), lo, &lp);
  REQUIRE(again.ok());
  for (size_t i = 0; i < lp.patches.size(); ++i) CHECK(again.value().patches[i] == lp.patches[i]);
  CHECK(paramOf(again.value(), tuningKey(f.tMos, "generator"))->value == 690.0f);
  CHECK(paramOf(again.value(), tuningKey(f.t31, "reference"))->value == 300.0f);

  // A shape change (structural) asks for the table of the new shape; only the tracks of that tuning change text.
  TuningDef d = findTuning(*f.snap(), f.tMos)->def;
  pq::tuning::MosParams mp = *d.mos();
  mp.n = 5;
  d.system = mp;
  REQUIRE(f.store.dispatch(SetTuningDef{f.tMos, d}).ok());
  auto shaped = lower(*f.snap(), lo, &again.value());
  REQUIRE(shaped.ok());
  REQUIRE(tuningNodes(patchOf(shaped.value(), f.mos)).size() == 1);
  CHECK(tuningNodes(patchOf(shaped.value(), f.mos))[0].table == 6);
  CHECK(patchOf(shaped.value(), f.mos) != patchOf(again.value(), f.mos));
  CHECK(patchOf(shaped.value(), f.lead) == patchOf(again.value(), f.lead));

  // A Scala tuning or a MODMOS has no node: static pitches (TU.3: there are no private tunings; a named Scala tuning).
  auto scl = pq::tuning::parseScl("! s.scl\nTwo\n 2\n 386.3\n 2/1\n", "s.scl");
  REQUIRE(scl.ok());
  auto sdef = makeScaleDef(std::move(*scl), std::nullopt);
  REQUIRE(sdef.ok());
  const TuningId tScala = f.store.ids().tuning();
  REQUIRE(f.store.dispatch(AddTuning{TuningSlot{tScala, "Scala", Colour{0x808080}, *sdef}}).ok());
  REQUIRE(f.store.dispatch(SetTrackTuning{f.lead, TuningAssignment::mainTuning(tScala)}).ok());
  auto priv = lower(*f.snap(), lo, &shaped.value());
  REQUIRE(priv.ok());
  CHECK(tuningNodes(patchOf(priv.value(), f.lead)).empty());
  mp.modmos = {0.0, 1.0};
  d.system = mp;
  REQUIRE(f.store.dispatch(SetTuningDef{f.tMos, d}).ok());
  auto modmos = lower(*f.snap(), lo, &priv.value());
  REQUIRE(modmos.ok());
  CHECK(tuningNodes(patchOf(modmos.value(), f.mos)).empty());
  CHECK(paramOf(modmos.value(), tuningKey(f.tMos, "generator")) == nullptr);
}

TEST_CASE("tuning playback: unmodulated projects render bit-identically to static pitches (the T3.17 golden)") {
  // The playback fixture's three tunings (12-EDO, 31-EDO, 5L2s) are all signals now: every MIDI track has a tuning
  // node. Unmodulated, the node passes each Degree note's static Hz through, so the render equals the golden made
  // before T2.6-fix1 sample for sample (not only within the golden tolerance).
  auto loaded = loadProject(fixtureDir("playback").string());
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  auto link = makeLink(loaded->project);
  CHECK(link->tuningTablesBuilt() == 3);
  const golden::Channels out = render(*link, 2.5);
  auto gold = engine::readWav(golden::goldenDir() / "audio" / "project_playback.wav");
  REQUIRE(gold.ok());
  REQUIRE(gold->channels.size() == out.size());
  CHECK(maxDiff(gold->channels, out) == 0.0);
  // The Degree notes really follow the nodes: their sequence notes carry the tuning signal.
  uint32_t following = 0;
  for (const auto& n : link->engine().timeline().sequence()->notes()) following += n.pitch.tuning != 0;
  CHECK(following == 6 + 5 + 4);  // Lead, Mos, Muted
}

TEST_CASE("tuning playback: a generator or reference change while playing is heard at the next block, no compile") {
  playback_fixture::Fixture fa, fb;
  auto a = makeLink(fa.snap()), b = makeLink(fb.snap());
  [[maybe_unused]] const ListenerId sub = fa.store.subscribe([&](const StoreEvent& e) { a->onDocumentChange(e); });
  Driver da{*a}, db{*b};
  a->play(0);
  b->play(0);
  da.run(225);  // 0.3 s: Mos's second note (degree 2, which moves with the generator) is sounding
  db.run(225);
  CHECK(maxDiff(da.out, db.out) == 0.0);
  const app::LinkStats s0 = a->stats();
  const engine::TimelineStats t0 = a->engine().timeline().stats();

  auto step = [&](const Command& c, const std::string& key, float value) {
    const size_t before = da.out[0].size();
    REQUIRE(fa.store.dispatch(c).ok());
    a->flush();
    CHECK(a->stats().compiles == s0.compiles);
    CHECK(a->stats().unitCompiles == s0.unitCompiles);
    CHECK(a->stats().sequencePublishes == s0.sequencePublishes);  // Degree notes follow the node: nothing to resolve
    da.run(1);
    db.run(1);
    const uint32_t slot = a->paramSlot(key);
    REQUIRE(slot != ProjectLink::kNoSlot);
    CHECK(a->engine().program()->projectParams()[slot] == value);
    CHECK(maxDiff(da.out, db.out, before, before + kBlock) > 1e-5);  // the very next block differs
  };
  step(SetTuningParam{fa.tMos, ParamKind::MosGenerator, 690.0}, tuningKey(fa.tMos, "generator"), 690.0f);
  CHECK(maxDiff(da.out, db.out, 0, 225 * kBlock) == 0.0);
  da.run(155);  // 0.507 s: Lead's second note (31-EDO degree 10) is sounding
  db.run(155);
  step(SetTuningParam{fa.t31, ParamKind::TuningReference, 300.0}, tuningKey(fa.t31, "reference"), 300.0f);
  // Held notes kept sounding (no sequence swap stopped them) and the edit stays audible.
  da.run(20);
  db.run(20);
  CHECK(a->engine().timeline().stats().stoppedOnSwap == t0.stoppedOnSwap);
  CHECK(maxDiff(da.out, db.out, da.out[0].size() - 20 * kBlock) > 1e-4);

  // Setting the generator back to the document's original value passes the static pitches through again: from the
  // next block on, the output equals the unedited link's... once the reference is back too.
  REQUIRE(fa.store.dispatch(SetTuningParam{fa.tMos, ParamKind::MosGenerator, 705.0}).ok());
  REQUIRE(fa.store.dispatch(SetTuningParam{fa.t31, ParamKind::TuningReference, pq::tuning::kDefaultReferenceHz}).ok());
  a->flush();
  CHECK(a->stats().compiles == s0.compiles);
  // Long enough for every voice started under the edit to end (Lead's 0.25 s notes, Mos's eighths, 250 ms release).
  da.run(1200);
  db.run(1200);
  const size_t n = da.out[0].size();
  CHECK(maxDiff(da.out, db.out, n - 100 * kBlock, n) <= 1e-6);
}

TEST_CASE("golden: a 5L2s generator automated across a region boundary (the pitch follows it, jumping only at the crossing)") {
  GlideFixture f;
  const fs::path dir = fixtureDir("tuning_automation");
  const fs::path wav = golden::goldenDir() / "audio" / "project_tuning_automation.wav";
  constexpr double kSeconds = 2.5;
  if (updateGoldens()) {
    fs::create_directories(dir);
    REQUIRE(saveProject(dir.string(), *f.snap()).ok());
  }
  auto loaded = loadProject(dir.string());
  REQUIRE_MESSAGE(loaded.ok(), (loaded.ok() ? std::string() : loaded.error().message));
  {  // the committed fixture is the project this test builds (IG.1-2: as it loads, its instruments in instrument groups)
    Project want = *f.snap();
    (void)migrateToInstrumentGroups(want);
    CHECK(*loaded->project == want);
  }

  auto link = makeLink(loaded->project);
  const app::LinkStats s0 = link->stats();
  const golden::Channels out = render(*link, kSeconds);
  CHECK(link->stats().compiles == s0.compiles);  // automation is not a compile
  REQUIRE(out.size() == 2);
  if (updateGoldens()) {
    fs::create_directories(wav.parent_path());
    REQUIRE(engine::writeWav(wav, out, static_cast<uint32_t>(kRate)).ok());
    MESSAGE("updated " << wav.string());
  }
  auto gold = engine::readWav(wav);
  REQUIRE_MESSAGE(gold.ok(), (gold.ok() ? std::string() : gold.error().message + " (PQ_UPDATE_GOLDENS=1)"));
  const golden::Comparison c = golden::compare(*gold, out, static_cast<uint32_t>(kRate));
  CHECK_MESSAGE(c.ok, c.message);

  // The pitch, cycle by cycle, against buildMOSScale at the lane's generator (block-rate automation: ≤ 0.03 c of
  // generator per block, a fraction of the 0.5 c tolerance). The cycles that straddle the crossing are excluded
  // from the comparison (their period mixes both pitches) and checked as the jump instead.
  const std::vector<Cycle> cs = cycles(out[0]);
  REQUIRE(cs.size() > 500);
  constexpr double kCrossingT = 1.0;  // seconds: the lane reaches 720 c at 1 s
  double worst = 0.0, worstStep = 0.0, worstStepAt = 0.0, otherStep = 0.0;
  uint32_t checked = 0;
  std::optional<double> lastBelow, firstAbove;  // cents of the last cycle before / first after the crossing
  double tBelow = 0.0, tAbove = 0.0;
  std::vector<double> gBelow, cBelow, gAbove, cAbove;
  double prevCents = 0.0;
  bool havePrev = false;
  for (const Cycle& cy : cs) {
    if (cy.t < 0.02 || cy.t > kSeconds - 0.01) continue;  // the attack's first cycles, the render's end
    const double g = generatorAt(cy.t);
    const double got = 1200.0 * std::log2(cy.hz / pq::tuning::kDefaultReferenceHz);
    const bool near = std::fabs(cy.t - kCrossingT) < 0.006;  // the cycles around the crossing (~2.5 periods)
    if (!near) {
      worst = std::max(worst, std::fabs(got - degreeCents(g, f.degree)));
      ++checked;
      if (cy.t < kCrossingT) {
        lastBelow = got;
        tBelow = cy.t;
      } else if (!firstAbove) {
        firstAbove = got;
        tAbove = cy.t;
      }
    }
    if (havePrev) {
      const double st = std::fabs(got - prevCents);
      if (st > worstStep) {
        worstStep = st;
        worstStepAt = cy.t;
      }
      if (!near) otherStep = std::max(otherStep, st);
    }
    prevCents = got;
    havePrev = true;
    if (g > kGenFrom + 1.0 && g < kCrossing - 1.0) {
      gBelow.push_back(g);
      cBelow.push_back(got);
    } else if (g > kCrossing + 1.0 && g < kGenTo - 1.0) {
      gAbove.push_back(g);
      cAbove.push_back(got);
    }
  }
  auto slope = [](const std::vector<double>& x, const std::vector<double>& y) {
    double mx = 0, my = 0;
    for (size_t i = 0; i < x.size(); ++i) mx += x[i], my += y[i];
    mx /= static_cast<double>(x.size());
    my /= static_cast<double>(y.size());
    double sxy = 0, sxx = 0;
    for (size_t i = 0; i < x.size(); ++i) sxy += (x[i] - mx) * (y[i] - my), sxx += (x[i] - mx) * (x[i] - mx);
    return sxy / sxx;
  };
  const double kBelow = (degreeCents(718.0, f.degree) - degreeCents(702.0, f.degree)) / 16.0;
  const double kAbove = (degreeCents(738.0, f.degree) - degreeCents(722.0, f.degree)) / 16.0;
  const double mBelow = slope(gBelow, cBelow), mAbove = slope(gAbove, cAbove);
  // At 3\5 the chain's 7th note passes the period: the degree changes chain step (its slope dc/dg) and jumps;
  // everywhere else the pitch is continuous. The measured jump is between the cycles just outside the crossing's
  // neighbourhood, so it is compared with buildMOSScale at those cycles' generators (the slope adds ~1 c over them).
  const double expectedJump = degreeCents(kCrossing + 1e-6, f.degree) - degreeCents(kCrossing - 1e-6, f.degree);
  REQUIRE(lastBelow);
  REQUIRE(firstAbove);
  const double jump = *firstAbove - *lastBelow;
  const double jumpAtCycles = degreeCents(generatorAt(tAbove), f.degree) - degreeCents(generatorAt(tBelow), f.degree);
  MESSAGE("degree " << f.degree << ": " << checked << " cycles, max |measured - buildMOSScale| " << worst
                    << " c; dc/dg " << mBelow << " below 720 c (expected " << kBelow << "), " << mAbove
                    << " above (expected " << kAbove << "); jump at the crossing " << jump << " c (expected "
                    << jumpAtCycles << " between those cycles, " << expectedJump << " at 720 c), largest step " << worstStep << " c at t = " << worstStepAt
                    << " s, largest step elsewhere " << otherStep << " c");
  CHECK(worst < 0.5);
  CHECK(std::fabs(mBelow - kBelow) < 0.02);
  CHECK(std::fabs(mAbove - kAbove) < 0.02);
  CHECK(std::fabs(expectedJump) > 10.0);
  CHECK(std::fabs(jumpAtCycles - expectedJump) < 2.0);
  CHECK(std::fabs(jump - jumpAtCycles) < 0.5);
  CHECK(std::fabs(worstStepAt - kCrossingT) < 0.006);
  CHECK(otherStep < 0.5);
  // The note's static Hz (unmodulated) is the generator of the document, 700 c: at the first block the lane gives
  // 700 c too, so the node passes the static pitch through.
  const auto pitches = resolveTrackPitches(*loaded->project, f.glide);
  REQUIRE(pitches.ok());
  REQUIRE(pitches.value().clips[0].notes[0].hz);
  CHECK(pitches.value().clips[0].notes[0].signal == f.t);
}

// ---- T4.12: Operator as a track's instrument (device chain, T4.1) through the playback link -----------------------
namespace {

// One MIDI track following main tuning `slot`, Operator (defaults: operator A, a sine) as its instrument, one Degree
// note per quarter (120 BPM: 0.5 s apart, 0.375 s long).
struct OperatorTrack {
  DocumentStore store;
  TrackId track;
  TuningId t;
  DeviceId op;
  OperatorTrack(const decltype(TuningDef::system)& system, const std::vector<int32_t>& degrees, int32_t perEquave) {
    IdSource& ids = store.ids();
    track = ids.track();
    t = ids.tuning();
    Batch b{"operator tuning fixture", {}};
    TuningSlot s{t, "tuning", Colour{0x2266AA}, {}};
    s.def.system = system;
    b.commands.push_back(AddTuning{s});
    b.commands.push_back(AddTrack{playback_fixture::track(track, TrackKind::Midi, "Op"), {}, kAppend});
    b.commands.push_back(SetTrackTuning{track, TuningAssignment::mainTuning(t)});
    std::vector<Note> notes;
    for (size_t i = 0; i < degrees.size(); ++i) {
      const int32_t d = degrees[i];
      const int32_t e = d >= 0 ? d / perEquave : -((-d + perEquave - 1) / perEquave);
      notes.push_back(playback_fixture::note(ids, static_cast<pq::Ticks>(i) * pq::kPpq, pq::kPpq * 3 / 4, d - e * perEquave, e));
    }
    b.commands.push_back(AddClip{track, playback_fixture::clip(ids, 0, 4 * pq::kTicksPerWhole, notes, "Op")});
    const Status st = store.dispatch(b);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    playback_fixture::wireSeries(store);  // TX.all-free: wired in series
    op = test_blocks::addModule(store, track, "operator", 0);  // GU.11: the Operator module (its group) at the notes
  }
};

// The pitch of note i (zero crossings over 50 … 300 ms into it), left channel.
double notePitch(const golden::Channels& out, size_t i) {
  const size_t from = static_cast<size_t>((0.5 * static_cast<double>(i) + 0.05) * kRate);
  const size_t to = static_cast<size_t>((0.5 * static_cast<double>(i) + 0.30) * kRate);
  const std::vector<float> seg(out[0].begin() + static_cast<std::ptrdiff_t>(from), out[0].begin() + static_cast<std::ptrdiff_t>(to));
  const std::vector<Cycle> cs = cycles(seg);
  REQUIRE(cs.size() > 4);
  double sum = 0.0;
  for (const Cycle& c : cs) sum += c.hz;
  return sum / static_cast<double>(cs.size());
}

}  // namespace

TEST_CASE("tuning playback: an Operator chain plays 31edo and a MOS at the tuning signal's pitches (T4.12)") {
  using pq::tuning::kDefaultReferenceHz;
  // 31edo: degrees across two equaves.
  const std::vector<int32_t> d31{-31, -13, 0, 5, 18, 31, 44};
  {
    OperatorTrack f(pq::tuning::Edo::make(31).value(), d31, 31);
    auto link = makeLink(f.store.current());
    CHECK(link->stats().compiles >= 1);
    const golden::Channels out = render(*link, 0.5 * static_cast<double>(d31.size()));
    double worst = 0.0;
    for (size_t i = 0; i < d31.size(); ++i) {
      const double want = kDefaultReferenceHz * std::exp2(static_cast<double>(d31[i]) / 31.0);
      worst = std::max(worst, std::fabs(1200.0 * std::log2(notePitch(out, i) / want)));
    }
    MESSAGE("Operator in 31edo: max pitch error " << worst << " cents");
    CHECK(worst < 0.01);
  }
  // 5L2s defined at 700 c, its generator moved to 696 c by a tuning param edit (no compile): Operator follows the
  // signal, not the notes' static pitches.
  const std::vector<int32_t> dMos{0, 1, 2, 3, 4, 5, 6, 7, 9};
  OperatorTrack f(glideMos(700.0), dMos, 7);
  auto link = makeLink(f.store.current());
  [[maybe_unused]] const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { link->onDocumentChange(e); });
  const uint64_t compiles = link->stats().compiles;
  REQUIRE(f.store.dispatch(SetTuningParam{f.t, ParamKind::MosGenerator, 696.0}).ok());
  link->flush();
  CHECK(link->stats().compiles == compiles);
  const golden::Channels out = render(*link, 0.5 * static_cast<double>(dMos.size()));
  double worst = 0.0;
  for (size_t i = 0; i < dMos.size(); ++i) {
    const int32_t e = dMos[i] / 7;
    const double want = kDefaultReferenceHz * std::exp2(degreeCents(696.0, dMos[i] - 7 * e) / 1200.0 + e);
    worst = std::max(worst, std::fabs(1200.0 * std::log2(notePitch(out, i) / want)));
  }
  MESSAGE("Operator in 5L2s at 696 c: max pitch error " << worst << " cents");
  CHECK(worst < 0.01);
}

TEST_CASE("tuning playback (VP.1): a MIDI clip's keys lower as the degrees they play — the same Hz, the tuning signal with "
          "its degree / equave, voice.key the key itself; a moved key follows as its new degree") {
  playback_fixture::Fixture f;
  auto lowered = [](const Snapshot& s) {
    auto link = makeLink(s);
    (void)render(*link, 0.01);  // the published sequence is swapped in by the first blocks
    std::vector<engine::SequenceImage::Note> out;
    REQUIRE(link->engine().timeline().sequence() != nullptr);
    for (const auto& n : link->engine().timeline().sequence()->notes()) out.push_back(n);
    return out;
  };
  auto byId = [](const std::vector<engine::SequenceImage::Note>& v, uint32_t id) {
    for (const auto& n : v)
      if (n.id == id) return n;
    FAIL("note not lowered");
    return v.front();
  };
  const std::vector<engine::SequenceImage::Note> before = lowered(f.snap());
  const ClipRef ref{f.mos, f.mosClip};
  const auto conv = ops::convertClipMode(*f.snap(), ref, NoteClipMode::Midi);
  REQUIRE(conv.ok());
  REQUIRE(f.store.dispatch(conv->command).ok());
  const Track* mos = findTrackPtr(*f.snap(), f.mos);
  const NoteClip& clip = *mos->clips.front().clip;
  REQUIRE(clip.mode == NoteClipMode::Midi);
  const std::vector<engine::SequenceImage::Note> after = lowered(f.snap());
  for (const doc::Note& n : clip.notes) {
    CAPTURE(n.id.value);
    const NoteConverted* w = findNoteConverted(clip, n.id);
    REQUIRE(w != nullptr);
    const auto b = byId(before, n.id.value), a = byId(after, n.id.value);
    CHECK(a.hz == b.hz);
    CHECK(a.pitch == b.pitch);  // the same tuning node, Degree follow, degree and equave
    CHECK(a.pitch.tuning != 0);
    CHECK(a.pitch.kind == engine::PitchFollowKind::Degree);
    CHECK(a.pitch.degree == w->original.degree());
    CHECK(a.pitch.equave == w->original.equave());
    CHECK(a.key == n.pitch.key());
    CHECK(a.key == b.key);  // 5L2s, consecutive keys: 60 + the absolute degree, as the Degree note's key
  }
  // Up one key: the next degree of the tuning.
  const doc::Note first = *clip.notes.begin();
  REQUIRE(f.store.dispatch(pq::test_notes::moveNote(ref, first, first.start, tuning::PitchId::fromKey(first.pitch.key() + 1))).ok());
  const auto moved = byId(lowered(f.snap()), first.id.value);
  CHECK(moved.key == first.pitch.key() + 1);
  CHECK(moved.pitch.degree == (first.pitch.key() + 1 - 60) % 7);
  CHECK(moved.pitch.equave == (first.pitch.key() + 1 - 60) / 7);
  // The track's note input decides what its keys play: a change is a Sequence edit, and a link that follows the store
  // lowers the MIDI clip again (Hz input: the keys' frozen Hz follow the reference), exactly as a fresh link does.
  auto live = makeLink(f.snap());
  const ListenerId sub = f.store.subscribe([&](const StoreEvent& e) { live->onDocumentChange(e); });
  REQUIRE(f.store.dispatch(SetNoteInput{f.mos, NoteInput{NoteInputMode::Hz, InputKeyMap::TwelveTetHz}}).ok());
  CHECK((f.store.lastChanges().flags & kChangeSequence) != 0);
  live->flush();
  (void)render(*live, 0.01);  // a block or two: the new sequence is swapped in
  REQUIRE(live->engine().timeline().sequence() != nullptr);
  const std::vector<engine::SequenceImage::Note> fresh = lowered(f.snap());
  std::vector<engine::SequenceImage::Note> followed;
  for (const auto& n : live->engine().timeline().sequence()->notes()) followed.push_back(n);
  for (const doc::Note& n : findTrackPtr(*f.snap(), f.mos)->clips.front().clip->notes) {
    CAPTURE(n.id.value);
    const auto a = byId(followed, n.id.value), b = byId(fresh, n.id.value);
    CHECK(a.hz == b.hz);
    CHECK(a.pitch == b.pitch);
    CHECK(a.pitch.kind == engine::PitchFollowKind::Reference);
    CHECK(a.hz == doctest::Approx(440.0 * std::exp2((n.pitch.key() - 69) / 12.0)).epsilon(1e-6));  // 12-TET keys
  }
  f.store.unsubscribe(sub);
}
