// JF.1: the meta-of-Math corpus (meta_math_corpus.h).
#include "meta_math_corpus.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>

#include "pq/core/time.h"
#include "pq/document/commands.h"
#include "pq/document/math_expr.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules.h"
#include "pq/document/modules_effects.h"
#include "pq/document/modules_math.h"
#include "pq/dsp/curve.h"

namespace pq::jf {

using namespace pq::doc;

const char* regimeName(Regime r) noexcept {
  switch (r) {
    case Regime::Const: return "const";
    case Regime::Moving: return "moving";
    case Regime::Audio: return "audio";
  }
  return "?";
}
const char* sideName(Side s) noexcept {
  switch (s) {
    case Side::None: return "none";
    case Side::Stock: return "stock";
    case Side::Meta: return "meta";
  }
  return "?";
}

namespace {

[[noreturn]] void die(const std::string& what) {
  std::fprintf(stderr, "meta math corpus: %s\n", what.c_str());
  std::exit(9);
}

engine::UnitBackend gBackend;  // lint-static-ok: bench / test setup, before any rig

const std::string kMain(kMainPort);
const std::string kOut = "out";

// ---- the pairs ---------------------------------------------------------------------------------------------------------

// TPT state-variable low-pass (Simper): g = tan(π fc / sr), k = 1 / Q, a1 = 1 / (1 + g (g + k)), a2 = g a1, a3 = g a2;
// v3 = x − ic2; v1 = a1 ic1 + a2 v3; v2 = ic2 + a2 ic1 + a3 v3; ic1 ← 2 v1 − ic1; ic2 ← 2 v2 − ic2; lp = v2.
// Seven Math modules; the two states are two modules reading each other one sample late (a feedback loop ACROSS
// modules). lp = v2 = (ic2 + ic2[−1]) / 2 (from ic2 ← 2 v2 − ic2).
Sig svfMeta(Build& b, const Sig& x, const Sig& cutoff, const Sig& q) {
  const DeviceId g = b.math("tan(3.14159265358979323846 * A / sr)");
  b.into(cutoff, g, 'A');
  const DeviceId a1 = b.math("1 / (1 + A * (A + 1 / B))");
  b.into(Sig{g, kMain}, a1, 'A');
  b.into(q, a1, 'B');
  const DeviceId a2 = b.math("A * B");
  b.into(Sig{g, kMain}, a2, 'A');
  b.into(Sig{a1, kMain}, a2, 'B');
  const DeviceId a3 = b.math("A * B");
  b.into(Sig{g, kMain}, a3, 'A');
  b.into(Sig{a2, kMain}, a3, 'B');
  const DeviceId ic1 = b.math("2 * (B * y[-1] + C * (A - D[-1])) - y[-1]");
  const DeviceId ic2 = b.math("2 * (y[-1] + C * B[-1] + D * (A - y[-1])) - y[-1]");
  b.into(x, ic1, 'A');
  b.into(Sig{a1, kMain}, ic1, 'B');
  b.into(Sig{a2, kMain}, ic1, 'C');
  b.into(Sig{ic2, kMain}, ic1, 'D');
  b.into(x, ic2, 'A');
  b.into(Sig{ic1, kMain}, ic2, 'B');
  b.into(Sig{a2, kMain}, ic2, 'C');
  b.into(Sig{a3, kMain}, ic2, 'D');
  const DeviceId lp = b.math("(A + A[-1]) / 2");
  b.into(Sig{ic2, kMain}, lp, 'A');
  return Sig{lp, kMain};
}
Sig svfStock(Build& b, const Sig& x, const Sig& cutoff, const Sig& q) {
  const DeviceId f = b.atom("svf");
  b.setting(f, "mode", 0.0);
  b.setting(f, "prewarp", 1.0);  // bilinear: the TPT design above
  b.wire(x, f, "x");
  b.wire(cutoff, f, "cutoff");
  b.wire(q, f, "q");
  return Sig{f, kOut};
}

// One-pole low-pass ("tone"), time constant T seconds: r = exp(−1 / (T sr)), y ← y + (1 − r)(x − y). Stock: follow
// with attack = release = T (the same one-pole: atoms.h).
Sig toneMeta(Build& b, const Sig& x, const Sig& t) {
  const DeviceId g = b.math("1 - exp(-1 / (A * sr))");
  b.into(t, g, 'A');
  const DeviceId lp = b.math("y[-1] + B * (A - y[-1])");
  b.into(x, lp, 'A');
  b.into(Sig{g, kMain}, lp, 'B');
  return Sig{lp, kMain};
}

void svfPair(Build& b, bool meta) {
  const Sig cutoff = b.moving(200.0, 4000.0, 1000.0);
  const Sig q = b.knob(0.5, 10.0, 0.8);
  b.out = meta ? svfMeta(b, b.x, cutoff, q) : svfStock(b, b.x, cutoff, q);
}

void tonePair(Build& b, bool meta) {
  const Sig t = b.moving(0.00005, 0.002, 0.0003);
  if (meta) {
    b.out = toneMeta(b, b.x, t);
    return;
  }
  const DeviceId f = b.atom("follow");
  b.wire(b.x, f, "x");
  b.wire(t, f, "attack");
  b.wire(t, f, "release");
  b.out = Sig{f, kOut};
}

// Two VCAs and a mixer: x · G1 + x · G2.
void vcaPair(Build& b, bool meta) {
  const Sig g1 = b.moving(0.0, 1.0, 0.5);
  const Sig g2 = b.knob(0.0, 1.0, 0.3);
  if (meta) {
    const DeviceId m1 = b.math("A * B"), m2 = b.math("A * B"), mix = b.math("A + B");
    b.into(b.x, m1, 'A');
    b.into(g1, m1, 'B');
    b.into(b.x, m2, 'A');
    b.into(g2, m2, 'B');
    b.into(Sig{m1, kMain}, mix, 'A');
    b.into(Sig{m2, kMain}, mix, 'B');
    b.out = Sig{mix, kMain};
    return;
  }
  const DeviceId m1 = b.atom("mul"), m2 = b.atom("mul"), mix = b.atom("add");
  b.wire(b.x, m1, "a");
  b.wire(g1, m1, "b");
  b.wire(b.x, m2, "a");
  b.wire(g2, m2, "b");
  b.wire(Sig{m1, kOut}, mix, "a");
  b.wire(Sig{m2, kOut}, mix, "b");
  b.out = Sig{mix, kOut};
}

// The Saturator's Medium Curve (modules.cpp saturatorBlocks with Type 3, Soft Clip off): u = drive · x; tanh(u) ·
// output; x + dryWet · (wet − x). Stock: its blocks (gain, fast_tanh, gain, gain_add); meta: tanh as typed.
void saturatorPair(Build& b, bool meta) {
  const Sig drive = b.moving(0.5, 8.0, 3.0);
  const Sig output = b.knob(0.0, 1.0, 0.5);
  const Sig dryWet = b.knob(0.0, 1.0, 0.8);
  if (meta) {
    const DeviceId u = b.math("A * B"), t = b.math("tanh(A)"), o = b.math("A * B"), mix = b.math("A + C * (B - A)");
    b.into(b.x, u, 'A');
    b.into(drive, u, 'B');
    b.into(Sig{u, kMain}, t, 'A');
    b.into(Sig{t, kMain}, o, 'A');
    b.into(output, o, 'B');
    b.into(b.x, mix, 'A');
    b.into(Sig{o, kMain}, mix, 'B');
    b.into(dryWet, mix, 'C');
    b.out = Sig{mix, kMain};
    return;
  }
  const DeviceId u = b.atom("gain");
  b.setting(u, "start", 1.0);
  b.wire(b.x, u, "x");
  b.wire(drive, u, "g");
  const DeviceId t = b.atom("fast_tanh");
  b.wire(Sig{u, kOut}, t, "x");
  const DeviceId o = b.atom("gain");
  b.setting(o, "start", 1.0);
  b.wire(Sig{t, kOut}, o, "x");
  b.wire(output, o, "g");
  const DeviceId wet = b.atom("sub");
  b.wire(Sig{o, kOut}, wet, "a");
  b.wire(b.x, wet, "b");
  const DeviceId mix = b.atom("gain_add");
  b.setting(mix, "start", 1.0);
  b.wire(b.x, mix, "acc");
  b.wire(Sig{wet, kOut}, mix, "x");
  b.wire(dryWet, mix, "g");
  b.out = Sig{mix, kOut};
}

// A delay with feedback: y = (x + fb · y)[−2400] (50 ms). Stock: the Delay Tap's delay_fade with a feedback cable
// through a mul (the cable sums into its input).
void delayPair(Build& b, bool meta) {
  const Sig fb = b.moving(0.0, 0.9, 0.5);
  if (meta) {
    const DeviceId d = b.math("(A + B * y)[-2400]");
    b.into(b.x, d, 'A');
    b.into(fb, d, 'B');
    b.out = Sig{d, kMain};
    return;
  }
  const DeviceId d = b.atom("delay_fade");
  b.setting(d, "max", 0.1);
  const Sig time = b.knob(0.0, 0.1, 0.05);
  b.wire(time, d, "time");
  const DeviceId m = b.atom("mul");
  b.wire(Sig{d, kOut}, m, "a");
  b.wire(fb, m, "b");
  b.wire(b.x, d, "x");
  b.wire(Sig{m, kOut}, d, "x");
  b.out = Sig{d, kOut};
}

// Envelope follower: follow(|x|, attack, release) (DY.1).
void followerPair(Build& b, bool meta) {
  const Sig attack = b.moving(0.0005, 0.02, 0.002);
  const Sig release = b.knob(0.01, 0.5, 0.08);
  if (meta) {
    const DeviceId ab = b.math("abs(A)");
    b.into(b.x, ab, 'A');
    const DeviceId ga = b.math("1 - exp(-1 / (A * sr))"), gr = b.math("1 - exp(-1 / (A * sr))");
    b.into(attack, ga, 'A');
    b.into(release, gr, 'A');
    const DeviceId f = b.math("y[-1] + if(A > y[-1], B, C) * (A - y[-1])");
    b.into(Sig{ab, kMain}, f, 'A');
    b.into(Sig{ga, kMain}, f, 'B');
    b.into(Sig{gr, kMain}, f, 'C');
    b.out = Sig{f, kMain};
    return;
  }
  const DeviceId ab = b.atom("abs");
  b.wire(b.x, ab, "x");
  const DeviceId f = b.atom("follow");
  b.wire(Sig{ab, kOut}, f, "x");
  b.wire(attack, f, "attack");
  b.wire(release, f, "release");
  b.out = Sig{f, kOut};
}

// LFO tremolo: x · (0.5 + 0.5 · sin(2π · phase)), the phase a phasor at the rate. Stock: the LFO module's atoms
// (phasor → sine; depth / offset a muladd) → mul.
void lfoPair(Build& b, bool meta) {
  const Sig rate = b.moving(0.5, 20.0, 5.0);
  if (meta) {
    const DeviceId p = b.math("frac(y[-1] + A / sr)");
    b.into(rate, p, 'A');
    const DeviceId s = b.math("sin(2 * 3.14159265358979323846 * A)");
    b.into(Sig{p, kMain}, s, 'A');
    const DeviceId v = b.math("A * (0.5 + 0.5 * B)");
    b.into(b.x, v, 'A');
    b.into(Sig{s, kMain}, v, 'B');
    b.out = Sig{v, kMain};
    return;
  }
  const DeviceId p = b.atom("phasor");
  b.wire(rate, p, "hz");
  const DeviceId s = b.atom("sine");
  b.wire(Sig{p, kOut}, s, "phase");
  const DeviceId half = b.knob(0.0, 1.0, 0.5).dev;
  const DeviceId u = b.atom("muladd");
  b.wire(Sig{s, kOut}, u, "a");
  b.wire(Sig{half, std::string(kValueOutput)}, u, "b");
  b.wire(Sig{half, std::string(kValueOutput)}, u, "c");
  const DeviceId v = b.atom("mul");
  b.wire(b.x, v, "a");
  b.wire(Sig{u, kOut}, v, "b");
  b.out = Sig{v, kOut};
}

// The bigger patch: an LFO sweeps an SVF's cutoff (800 ± 600 Hz at 0.5 Hz), then drive · tanh, then a VCA — twelve
// Math modules, most of them one operation.
void chainPair(Build& b, bool meta) {
  const Sig drive = b.moving(0.5, 8.0, 2.0);
  const Sig rate = b.knob(0.1, 2.0, 0.5);
  const Sig q = b.knob(0.5, 10.0, 2.0);
  const Sig vol = b.knob(0.0, 1.0, 0.6);
  if (meta) {
    const DeviceId p = b.math("frac(y[-1] + A / sr)");
    b.into(rate, p, 'A');
    const DeviceId s = b.math("sin(2 * 3.14159265358979323846 * A)");
    b.into(Sig{p, kMain}, s, 'A');
    const DeviceId c = b.math("800 + 600 * A");
    b.into(Sig{s, kMain}, c, 'A');
    const Sig lp = svfMeta(b, b.x, Sig{c, kMain}, q);
    const DeviceId t = b.math("tanh(A * B)");
    b.into(lp, t, 'A');
    b.into(drive, t, 'B');
    const DeviceId v = b.math("A * B");
    b.into(Sig{t, kMain}, v, 'A');
    b.into(vol, v, 'B');
    b.out = Sig{v, kMain};
    return;
  }
  const DeviceId p = b.atom("phasor");
  b.wire(rate, p, "hz");
  const DeviceId s = b.atom("sine");
  b.wire(Sig{p, kOut}, s, "phase");
  const DeviceId c = b.atom("muladd");
  b.wire(Sig{s, kOut}, c, "a");
  b.wire(b.knob(0.0, 1000.0, 600.0), c, "b");
  b.wire(b.knob(0.0, 1000.0, 800.0), c, "c");
  const Sig lp = svfStock(b, b.x, Sig{c, kOut}, q);
  const DeviceId u = b.atom("mul");
  b.wire(lp, u, "a");
  b.wire(drive, u, "b");
  const DeviceId t = b.atom("fast_tanh");
  b.wire(Sig{u, kOut}, t, "x");
  const DeviceId v = b.atom("mul");
  b.wire(Sig{t, kOut}, v, "a");
  b.wire(vol, v, "b");
  b.out = Sig{v, kOut};
}

template <void (*F)(Build&, bool)>
void metaOf(Build& b) { F(b, true); }
template <void (*F)(Build&, bool)>
void stockOf(Build& b) { F(b, false); }

}  // namespace

const std::vector<Pair>& corpus() {
  static const std::vector<Pair> c = [] {  // lint-static-ok: a bench / test table
    using R = Regime;
    std::vector<Pair> v;
    auto add = [&](std::string name, std::string what, double tol, double moveTol, std::vector<Regime> rs,
                   void (*m)(Build&), void (*s)(Build&)) {
      Pair p;
      p.name = std::move(name);
      p.what = std::move(what);
      p.tolerance = tol;
      p.moveTolerance = moveTol;
      p.regimes = std::move(rs);
      p.meta = m;
      p.stock = s;
      v.push_back(std::move(p));
    };
    add("svf_lp", "svf (bilinear, LP, 1 stage)", 1e-3, 2e-2, {R::Const, R::Moving, R::Audio}, metaOf<svfPair>, stockOf<svfPair>);
    add("tone", "follow (attack = release)", 1e-4, 2e-2, {R::Const, R::Moving, R::Audio}, metaOf<tonePair>, stockOf<tonePair>);
    add("vca_mix", "mul, mul, add", 1e-6, 1e-6, {R::Const, R::Moving, R::Audio}, metaOf<vcaPair>, stockOf<vcaPair>);
    add("saturator", "Saturator blocks (gain, fast_tanh, gain, gain_add)", 1e-3, 5e-2, {R::Const, R::Moving, R::Audio}, metaOf<saturatorPair>, stockOf<saturatorPair>);
    add("delay_fb", "delay_fade + mul feedback", 1e-4, 2e-2, {R::Const, R::Moving}, metaOf<delayPair>, stockOf<delayPair>);
    add("follower", "abs, follow", 1e-4, 2e-2, {R::Const, R::Moving, R::Audio}, metaOf<followerPair>, stockOf<followerPair>);
    // (lfo: the Math phase is a float accumulator, the phasor a 32-bit fixed-point one: the float sum drifts by up to
    // ~1e-3 cycles over the test's ~30000 frames, measured 4.3e-3 relative)
    add("lfo", "LFO atoms (phasor, sine, muladd) + mul", 1e-2, 2e-2, {R::Const, R::Moving, R::Audio}, metaOf<lfoPair>, stockOf<lfoPair>);
    add("chain", "phasor, sine, muladd, svf, mul, fast_tanh, mul", 2e-3, 5e-2, {R::Const, R::Moving}, metaOf<chainPair>, stockOf<chainPair>);
    return v;
  }();
  return c;
}

void setBackend(const engine::UnitBackend& b) { gBackend = b; }

// ---- Build ---------------------------------------------------------------------------------------------------------------

Sig Build::knob(double lo, double hi, double v) {
  const DeviceId d = rig_.add(std::string(kValueDevice));
  if (!rig_.store_.dispatch(SetParamCurve{d, std::string(kValueParam), dsp::curvePreset(dsp::CurvePreset::Linear, lo, hi), true}).ok())
    die("curve");
  rig_.edit(ops::setDeviceParam(rig_.doc(), d, std::string(kValueParam), (v - lo) / (hi - lo)));
  return Sig{d, std::string(kValueOutput)};
}

Sig Build::moving(double lo, double hi, double v) {
  if (rig_.regime_ != Regime::Audio) {
    const Sig k = knob(lo, hi, v);
    rig_.movingKnob_ = k.dev;
    rig_.moveLo_ = lo, rig_.moveHi_ = hi, rig_.moveV_ = v;
    return k;
  }
  const DeviceId sine = rig_.add(std::string(kAtomDevicePrefix) + "sine_hz");
  rig_.connect(knob(0.0, 10.0, 3.0), sine, "hz");
  const DeviceId m = rig_.add(std::string(kAtomDevicePrefix) + "muladd");
  rig_.connect(Sig{sine, kOut}, m, "a");
  rig_.connect(knob(-1e6, 1e6, 0.5 * std::min(v - lo, hi - v)), m, "b");  // inside [lo, hi]
  rig_.connect(knob(-1e6, 1e6, v), m, "c");
  return Sig{m, kOut};
}

DeviceId Build::math(const std::string& text) {
  const DeviceId m = rig_.add(std::string(kModuleItemPrefix) + "math");
  rig_.edit(ops::setMathEquation(rig_.doc(), rig_.store_.ids(), m, text));
  rig_.intoGroup(m, rig_.meta_);
  ++rig_.modules_;
  return m;
}

void Build::into(const Sig& from, DeviceId math, char letter) {
  if (letter == 'A') {
    rig_.connect(from, math, kMain);
    return;
  }
  const std::optional<MathInfo> mi = mathInfo(rig_.doc(), math);
  const uint32_t l = static_cast<uint32_t>(letter - 'A');
  if (!mi || l >= mi->roles.sides.size() || !mi->roles.sides[l].valid()) die(std::string("no letter ") + letter);
  rig_.connect(from, mi->roles.sides[l].in, kMain);
}

DeviceId Build::atom(const std::string& name) {
  const DeviceId a = rig_.add(std::string(kAtomDevicePrefix) + name);
  rig_.intoGroup(a, rig_.inst_);
  return a;
}

void Build::wire(const Sig& from, DeviceId to, const std::string& param) { rig_.connect(from, to, param); }

void Build::setting(DeviceId d, const std::string& name, double v) {
  rig_.edit(ops::setDeviceSetting(rig_.doc(), d, name, v));
}

// ---- Rig -----------------------------------------------------------------------------------------------------------------

void Rig::edit(const ops::EditResult& e) {
  if (!e.ok()) die("edit: " + e.error().message);
  if (!store_.dispatch(e->command).ok()) die("dispatch");
}

DeviceId Rig::add(std::string patch) {
  const ops::EditResult e = ops::addDevice(doc(), store_.ids(), track_, std::move(patch), DeviceKind::AudioEffect, ops::kOffPath);
  edit(e);
  return e->devices.at(0);
}

DeviceId Rig::intoGroup(DeviceId d, DeviceId g) {
  edit(ops::setDeviceGroup(doc(), store_.ids(), nullptr, d, g));
  return d;
}

void Rig::connect(const Sig& from, DeviceId to, const std::string& param) {
  edit(ops::connectWire(doc(), store_.ids(), from.dev, from.port, to, param));
}

Rig::Rig(const Pair& p, Side side, Regime r, uint32_t voices, bool jit) : regime_(r) {
  track_ = [&] {
    const ops::EditResult e = ops::createTrack(doc(), store_.ids(), TrackKind::Midi);
    edit(e);
    return e->tracks.at(0);
  }();
  // The default instrument and its Out cable.
  const Track* t = findTrackPtr(doc(), track_);
  if (t == nullptr) die("no track");
  for (const DevicePtr& d : t->devices)
    if (d->module == kDefaultInstrumentKey) inst_ = d->id;
  if (!inst_.valid()) die("no default instrument");
  NoteClip c;
  c.id = store_.ids().clip();
  c.start = 0;
  c.length = 1000 * kPpq;
  std::vector<Note> notes;
  for (uint32_t v = 0; v < voices; ++v) {
    Note n;
    n.id = store_.ids().note();
    n.start = 0;
    n.length = 1000 * kPpq;
    n.pitch = tuning::PitchId::fromDegree(static_cast<int32_t>(v * 3) - 12, 0);
    n.velocity = 90.0f;
    notes.push_back(n);
  }
  c.notes = NoteSeq::fromNotes(std::move(notes)).value();
  if (!store_.dispatch(AddClip{track_, std::make_shared<const NoteClip>(std::move(c))}).ok()) die("clip");
  if (side != Side::None) {
    WireId outWire;
    Sig src;
    for (const Wire& w : wiresOf(doc()))
      if (w.to == inst_ && w.param == kGroupOutPort) outWire = w.id, src = Sig{w.from, w.port};
    if (!outWire.valid()) die("no wire into the instrument's Out");
    const WireId ws[1] = {outWire};
    edit(ops::deleteWires(doc(), ws));
    Build b(*this);
    if (side == Side::Meta) {
      meta_ = store_.ids().device();
      BlockSet set;
      DevicePtr g = makeGroup(meta_);
      auto gg = std::make_shared<Device>(*g);
      gg->name = p.name;
      set.devices.push_back(gg);
      const ops::EditResult e = ops::pasteBlocks(doc(), store_.ids(), track_, set, inst_);
      edit(e);
      meta_ = e->devices.at(0);
      connect(src, meta_, kMain);
      b.x = Sig{meta_, std::string(kGroupInPort)};
      p.meta(b);
      connect(b.out, meta_, std::string(kGroupOutPort));
      connect(Sig{meta_, kMain}, inst_, std::string(kGroupOutPort));
    } else {
      b.x = src;
      p.stock(b);
      connect(b.out, inst_, std::string(kGroupOutPort));
    }
  }
  app::LinkConfig cfg;
  cfg.compileThread = false;
  cfg.sleepAfterMs = 0.0f;
  cfg.blockFrames = kBlock;
  cfg.jit = jit;
  if (gBackend.fn != nullptr) cfg.jitBackend = gBackend;
  auto made = app::ProjectLink::create(cfg, store_.current());
  if (!made.ok()) die(made.error().message);
  link_ = std::move(made.value());
  sub_ = store_.subscribe([this](const StoreEvent& e) { link_->onDocumentChange(e); });
  link_->setLoop(views::TransportLoop{0, 60 * kPpq, true});
  link_->play(0);
  const app::LinkStats& st = link_->stats();
  if (st.refusedWires != 0 || st.invalidWires != 0 || st.typeCutWires != 0)
    std::fprintf(stderr, "  (%s %s: wires refused / invalid / cut: %u / %u / %u)\n", p.name.c_str(), sideName(side),
                 st.refusedWires, st.invalidWires, st.typeCutWires);
}

Rig::~Rig() { store_.unsubscribe(sub_); }

bool Rig::jitReady() {
  link_->collect();
  const app::JitStats js = link_->jitStats();
  return js.published + js.errors + js.stale >= js.wanted && js.refined + js.refineStale + js.refineErrors >= js.firstImages;
}

uint32_t Rig::jitErrors() { return static_cast<uint32_t>(link_->jitStats().errors + link_->jitStats().refineErrors); }

void Rig::move() {
  if (regime_ == Regime::Moving && movingKnob_.valid()) {  // ±40 % around the knob's value, ≈ 1 s per cycle
    ++moves_;
    const double v = moveV_ * (1.0 + 0.4 * std::sin(static_cast<double>(moves_) * 0.008));
    (void)store_.dispatch(SetDeviceParam{movingKnob_, std::string(kValueParam), (v - moveLo_) / (moveHi_ - moveLo_)});
  }
}

void Rig::process() {
  float* ch[2] = {l_.data(), r_.data()};
  link_->engine().process(engine::AudioBlock{nullptr, 0, ch, 2, kBlock, time_});
  time_ += kBlock;
}

}  // namespace pq::jf
