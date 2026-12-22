// TF.1: the note transform menu and popover — see pq/views/transform_menu.h.

#include "pq/views/transform_menu.h"
#include "pq/document/edit_devices.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <type_traits>
#include <utility>

namespace pq::views {

using doc::ops::TransformKind;
using doc::ops::TransformParams;
using ui::RadialBinding;
using ui::RadialChoice;
using ui::RadialItem;
using ui::RadialPlace;

TransformMemory& transformMemory(ViewContext& ctx) {
  std::shared_ptr<TransformMemory>& slot = ctx.transformMemorySlot();
  if (!slot) slot = std::make_shared<TransformMemory>();
  return *slot;
}

std::string transformKey(TransformKind k) {
  std::string s(doc::ops::transformName(k));
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

namespace {

// The outer ring: the transforms with controls (each opens its popover).
// (Time and Invert are here for their other settings — ×3/2, ×2/3; the lowest / highest note as the axis — beside
// their one-click forms on the inner ring.)
constexpr TransformKind kMenuOrder[] = {TransformKind::Arpeggiate, TransformKind::Strum,    TransformKind::Ornament,
                                        TransformKind::Connect,    TransformKind::Recombine, TransformKind::Invert,
                                        TransformKind::Time,       TransformKind::Quantize,  TransformKind::Span,
                                        TransformKind::Humanize,   TransformKind::Velocity};
constexpr TransformKind kGenerators[] = {TransformKind::Rhythm, TransformKind::Seed, TransformKind::Stacks};  // TF.2

// BR17.A: the inner ring: one-shot actions (no controls, no popover; a click applies, the menu stays open).
struct QuickAction {
  const char* key;
  const char* label;
  const char* info;
  TransformKind kind;
  int32_t num, den;  // Time
};
constexpr QuickAction kQuick[] = {
    {"time-double", "\xC3\x97" "2", "Twice as slow: every start and length doubled, from the first note. Click again to double again.",
     TransformKind::Time, 2, 1},
    {"time-half", "\xC3\xB7" "2", "Twice as fast: every start and length halved, from the first note. Click again to halve again.",
     TransformKind::Time, 1, 2},
    {"legato", "Legato", "Every note lasts until the next note starts (the notes of a chord end together).", TransformKind::Span, 0, 0},
    {"reverse", "Reverse", "Plays the notes backwards in time: the last note first. Pitches, lengths and velocities stay.",
     TransformKind::Reverse, 0, 0},
    {"invert-once", "Invert", "Turns the pitches upside down around the middle of the lowest and highest note, in steps of the tuning.",
     TransformKind::Invert, 0, 0},
};

// What each transform does (the Info view while its bubble is highlighted).
const char* infoOf(TransformKind k) {
  switch (k) {
    case TransformKind::Arpeggiate:
      return "Plays each chord (notes that overlap in time) as a run of single notes: a style, a rate, a gate, and passes that "
             "climb by tuning steps.";
    case TransformKind::Strum: return "Delays each chord's notes one after another, lowest first (or highest first), like a strummed guitar.";
    case TransformKind::Ornament: return "Adds a flam (a quiet copy just before) or grace notes before each note.";
    case TransformKind::Connect: return "Fills the gaps of a melody with passing notes that walk from each note to the next in tuning steps.";
    case TransformKind::Recombine: return "Rotates, shuffles or mirrors the pitches, rhythm, lengths or velocities between the notes.";
    case TransformKind::Quantize: return "Moves note starts (and ends) to a grid, fully or by a percentage.";
    case TransformKind::Span: return "Changes note lengths: legato, staccato, one fixed length, or scaled.";
    case TransformKind::Humanize: return "Small seeded random changes of timing, velocity and length.";
    case TransformKind::Velocity: return "A velocity ramp over time, a random spread, or velocities pulled towards their average.";
    case TransformKind::Reverse: return "Plays the notes backwards in time.";
    case TransformKind::Invert:
      return "Turns the pitches upside down, in steps of the tuning: around the middle, the lowest or the highest note.";
    case TransformKind::Time: return "Stretches or squeezes the notes in time: \xC3\xB7" "2, \xC3\x97" "2, \xC3\x97" "3/2, \xC3\x97" "2/3.";
    case TransformKind::Rhythm: return "Makes a Euclidean rhythm on one pitch over the selected range (or the loop).";
    case TransformKind::Seed: return "Makes random notes in a range of tuning degrees over the selected range (or the loop).";
    case TransformKind::Stacks: return "Makes chords stacked from the tuning's own degrees over the selected range (or the loop).";
  }
  return "";
}

// Why a transform changed nothing (the popover's note line, the status line).
std::string whyNothing(TransformKind k) {
  switch (k) {
    case TransformKind::Arpeggiate:
    case TransformKind::Strum: return "No chord here: this needs notes that overlap in time";
    case TransformKind::Connect: return "Nothing to connect: this needs notes of different pitch one after another";
    case TransformKind::Recombine: return "Nothing to exchange: this needs at least two notes";
    default: return "Nothing to change with these settings";
  }
}

// BR17.A2 (ticket 2026-12-17_22-03-02): Space / Shift+Space play and stop while the ring or a popover is open (the
// preview is applied: it is what plays).
std::function<bool(const ui::KeyEvent&)> transportKeys(ViewContext& ctx) {
  return [&ctx](const ui::KeyEvent& e) {
    if (e.key != ui::key::kSpace || e.repeat || (e.mods & (ui::mod::kCtrl | ui::mod::kAlt | ui::mod::kSuper)) != 0) return false;
    const ui::ActionIndex a = ctx.actions().find((e.mods & ui::mod::kShift) ? "transport.continue" : "transport.playStop");
    return a != ui::kNoAction && ctx.actions().invoke(a);
  };
}

std::vector<doc::ops::TransformTarget> targetsOf(const TransformHost& h) {
  std::vector<doc::ops::TransformTarget> t;
  t.reserve(h.targets.size());
  for (const TransformScope& s : h.targets) t.push_back({s.clip, s.notes, s.gridOrigin});
  return t;
}

// One popover: its transform, the store gesture its previews run in, the snapshot they are built from.
struct Session {
  Session(ViewContext& c, TransformHost h, TransformKind k) : ctx(c), host(std::move(h)), kind(k) {}
  ViewContext& ctx;
  TransformHost host;
  TransformKind kind;
  doc::Snapshot base;
  bool gesture = false;
  bool finished = false;
  std::string note;  // BR17.A: why the transform does nothing right now (the popover's note line; "" when it acts)

  TransformParams& params() { return transformMemory(ctx).params; }
  std::string name() const { return std::string(doc::ops::transformName(kind)); }

  void preview() {
    if (finished) return;
    doc::DocumentStore& st = ctx.store();
    if (!gesture) {
      if (st.inGesture()) {  // another gesture holds the store: nothing previews (Apply then edits once)
        ctx.setStatus(name() + ": the document is busy");
        return;
      }
      base = st.current();
      if (const Status s = st.beginGesture(name()); !s) {
        ctx.setStatus(name() + ": " + s.error().message);
        return;
      }
      gesture = true;
    }
    TransformParams t = params();
    t.kind = kind;
    const std::optional<Grid> g = host.grid ? host.grid() : std::nullopt;
    const std::vector<doc::ops::TransformTarget> targets = targetsOf(host);
    const doc::ops::EditResult e = doc::ops::transformClips(*base, st.ids(), targets, t, g ? &*g : nullptr);
    if (!e) {
      note = e.error().message;
      ctx.setStatus(name() + ": " + note);
      (void)st.dispatchReplacing(doc::Batch{name(), {}});  // the notes as they were
      return;
    }
    if (const Status s = st.dispatchReplacing(e->command); !s) {
      note = s.error().message;
      ctx.setStatus(name() + ": " + note);
      return;
    }
    note = e->empty() ? whyNothing(kind) : std::string();
    if (host.adopt) host.adopt(*e);
  }

  void apply() {
    if (finished) return;
    finished = true;
    if (gesture && ctx.store().inGesture()) (void)ctx.store().commitGesture();
    transformMemory(ctx).last = kind;
  }

  void cancel() {
    if (finished) return;
    finished = true;
    if (gesture && ctx.store().inGesture()) (void)ctx.store().cancelGesture();
    if (host.restore) host.restore();
  }
};
using SPtr = std::shared_ptr<Session>;

// A control's value is an integer field of the remembered settings; a change re-previews.
using Field = int32_t& (*)(TransformParams&);

ui::ValueSpec spec(double lo, double hi, double def, std::string unit = {}) {
  ui::ValueSpec s;
  s.min = lo;
  s.max = hi;
  s.def = def;
  s.step = 1.0;
  s.keyStep = 1.0;
  s.decimals = 0;
  s.dragPixels = std::clamp((hi - lo) * 2.0, 120.0, 320.0);
  s.unit = std::move(unit);
  return s;
}

RadialBinding bind(const SPtr& s, Field f) {
  RadialBinding b;
  b.get = [s, f] { return static_cast<double>(f(s->params())); };
  b.set = [s, f](double v) {
    const int32_t n = static_cast<int32_t>(std::lround(v));
    int32_t& field = f(s->params());
    if (field == n) return;
    field = n;
    s->preview();
  };
  return b;
}

RadialItem knob(const SPtr& s, std::string key, std::string label, ui::ValueSpec sp, Field f, int8_t row,
                std::function<bool()> enabled = {}) {
  RadialBinding b = bind(s, f);
  b.enabled = std::move(enabled);
  return RadialItem::knob(std::move(key), std::move(label), std::move(sp), std::move(b), RadialPlace::below(row));
}

RadialItem chips(const SPtr& s, std::string key, std::vector<RadialChoice> choices, Field f, int8_t row) {
  return RadialItem::chips(std::move(key), std::move(choices), bind(s, f), RadialPlace::below(row));
}

// Chips choosing an enum field (`f`: P& → E&; a chip's value is the enumerator's).
template <class F>
RadialItem enumChips(const SPtr& s, std::string key, std::vector<RadialChoice> choices, F f, int8_t row) {
  using E = std::remove_reference_t<decltype(f(std::declval<TransformParams&>()))>;
  RadialBinding b;
  b.get = [s, f] { return static_cast<double>(static_cast<int32_t>(f(s->params()))); };
  b.set = [s, f](double v) {
    const E e = static_cast<E>(static_cast<int32_t>(std::lround(v)));
    E& field = f(s->params());
    if (field == e) return;
    field = e;
    s->preview();
  };
  return RadialItem::chips(std::move(key), std::move(choices), std::move(b), RadialPlace::below(row));
}

// A seed (the knob shows it) and Re-roll (a new seed: the next of a fixed sequence, so re-rolls replay alike).
void seedItems(std::vector<RadialItem>& items, const SPtr& s, uint32_t& (*seed)(TransformParams&), int8_t row,
               std::function<bool()> enabled = {}) {
  RadialBinding k;
  k.get = [s, seed] { return static_cast<double>(seed(s->params())); };
  k.set = [s, seed](double v) {
    const uint32_t n = static_cast<uint32_t>(std::clamp<long>(std::lround(v), 1, 9999));
    if (seed(s->params()) == n) return;
    seed(s->params()) = n;
    s->preview();
  };
  k.enabled = enabled;
  items.push_back(RadialItem::knob("seed", "Seed", spec(1, 9999, 1), std::move(k), RadialPlace::below(row)));
  RadialBinding r;
  r.get = [] { return 0.0; };
  r.set = [s, seed](double v) {
    if (v == 0.0) return;
    uint32_t& x = seed(s->params());
    x = static_cast<uint32_t>((uint64_t{x} * 48271u) % 9973u) + 1u;
    s->preview();
  };
  r.enabled = std::move(enabled);
  items.push_back(RadialItem::toggle("reroll", "Re-roll", std::move(r), RadialPlace::below(row)));
}

// A switch on a bool of the settings.
RadialItem boolToggle(const SPtr& s, std::string key, std::string label, bool& (*f)(TransformParams&), int8_t row) {
  RadialBinding b;
  b.get = [s, f] { return f(s->params()) ? 1.0 : 0.0; };
  b.set = [s, f](double v) {
    bool& x = f(s->params());
    if (x == (v != 0.0)) return;
    x = v != 0.0;
    s->preview();
  };
  return RadialItem::toggle(std::move(key), std::move(label), std::move(b), RadialPlace::below(row));
}

std::vector<RadialChoice> rateChoices(bool grid = true) {
  std::vector<RadialChoice> c;
  if (grid) c.push_back({"Grid", 0, {}});
  c.push_back({"1/8", 2, {}});
  c.push_back({"1/8T", 3, {}});
  c.push_back({"1/16", 4, {}});
  c.push_back({"1/16T", 6, {}});
  c.push_back({"1/32", 8, {}});
  return c;
}

using P = TransformParams;
std::vector<RadialItem> controlsOf(const SPtr& s) {
  std::vector<RadialItem> it;
  switch (s->kind) {
    case TransformKind::Arpeggiate: {
      // BR17.A: the Arpeggiator module's styles (its names), three rows of chips on one binding.
      using A = doc::ops::ArpeggiateParams;
      RadialBinding sb;
      sb.get = [s] { return static_cast<double>(static_cast<int32_t>(s->params().arpeggiate.style)); };
      sb.set = [s](double v) {
        const A::Style st = static_cast<A::Style>(std::clamp(static_cast<int32_t>(std::lround(v)), 0, A::kStyleCount - 1));
        if (s->params().arpeggiate.style == st) return;
        s->params().arpeggiate.style = st;
        s->preview();
      };
      const auto shared = std::make_shared<const RadialBinding>(std::move(sb));
      constexpr int32_t kPerRow = 6;
      for (int32_t row = 0; row * kPerRow < A::kStyleCount; ++row) {
        std::vector<RadialChoice> c;
        for (int32_t i = row * kPerRow; i < std::min((row + 1) * kPerRow, A::kStyleCount); ++i)
          c.push_back({std::string(doc::ops::arpeggiateStyleName(static_cast<A::Style>(i))), i, {}});
        it.push_back(RadialItem::chips("style", std::move(c), shared, RadialPlace::below(static_cast<int8_t>(row))));
      }
      it.push_back(chips(s, "rate", rateChoices(), [](P& p) -> int32_t& { return p.arpeggiate.rate; }, 3));
      it.push_back(knob(s, "gate", "Gate", spec(5, 100, 100, "%"), [](P& p) -> int32_t& { return p.arpeggiate.gate; }, 4));
      {
        RadialItem steps = knob(s, "steps", "Steps", spec(0, 8, 0), [](P& p) -> int32_t& { return p.arpeggiate.steps; }, 4);
        auto b = std::make_shared<RadialBinding>(*steps.binding);
        b->format = [](double v) { return v < 0.5 ? std::string("\xE2\x88\x9E") : std::to_string(static_cast<int32_t>(std::lround(v))); };
        steps.binding = std::move(b);
        it.push_back(std::move(steps));
      }
      it.push_back(knob(s, "distance", "Distance", spec(-24, 24, 0, "st"), [](P& p) -> int32_t& { return p.arpeggiate.distance; }, 4));
      seedItems(it, s, [](P& p) -> uint32_t& { return p.arpeggiate.seed; }, 4, [s] {
        const A::Style st = s->params().arpeggiate.style;
        return st == A::Style::Random || st == A::Style::RandomOther || st == A::Style::RandomOnce;
      });
      break;
    }
    case TransformKind::Strum:
      it.push_back(knob(s, "amount", "Strum", spec(-400, 400, 50, "%"), [](P& p) -> int32_t& { return p.strum.amount; }, 0));
      it.push_back(knob(s, "tension", "Tension", spec(-100, 100, 0), [](P& p) -> int32_t& { return p.strum.tension; }, 0));
      // BR17.A: off (default): the notes move later and keep their length; on (Live's): their ends stay.
      it.push_back(boolToggle(s, "keepEnd", "Keep end", [](P& p) -> bool& { return p.strum.keepEnd; }, 0));
      break;
    case TransformKind::Ornament: {
      std::vector<RadialItem> grace;
      grace.push_back(knob(s, "count", "Notes", spec(1, 4, 1), [](P& p) -> int32_t& { return p.ornament.count; }, 0));
      grace.push_back(knob(s, "pitch", "From", spec(-12, 12, 1, "st"), [](P& p) -> int32_t& { return p.ornament.pitch; }, 0));
      it.push_back(enumChips(s, "mode", {{"Flam", 0, {}}, {"Grace", 1, std::move(grace)}},
                         [](P& p) -> auto& { return p.ornament.mode; }, 0));
      it.push_back(knob(s, "position", "Before", spec(5, 200, 50, "%"), [](P& p) -> int32_t& { return p.ornament.position; }, 1));
      it.push_back(knob(s, "velocity", "Velocity", spec(1, 200, 70, "%"), [](P& p) -> int32_t& { return p.ornament.velocity; }, 1));
      it.push_back(knob(s, "chance", "Chance", spec(0, 100, 100, "%"), [](P& p) -> int32_t& { return p.ornament.chance; }, 1));
      seedItems(it, s, [](P& p) -> uint32_t& { return p.ornament.seed; }, 2);
      break;
    }
    case TransformKind::Recombine: {
      it.push_back(enumChips(s, "dim", {{"Pitch", 0, {}}, {"Rhythm", 1, {}}, {"Length", 2, {}}, {"Velocity", 3, {}}},
                         [](P& p) -> auto& { return p.recombine.dim; }, 0));
      std::vector<RadialItem> rot;
      rot.push_back(knob(s, "rotate", "Places", spec(-16, 16, 1), [](P& p) -> int32_t& { return p.recombine.rotate; }, 0));
      std::vector<RadialItem> shuf;
      seedItems(shuf, s, [](P& p) -> uint32_t& { return p.recombine.seed; }, 0);
      it.push_back(enumChips(s, "mode", {{"Rotate", 0, std::move(rot)}, {"Shuffle", 1, std::move(shuf)}, {"Mirror", 2, {}}},
                         [](P& p) -> auto& { return p.recombine.mode; }, 1));
      break;
    }
    case TransformKind::Quantize: {
      std::vector<RadialChoice> g = rateChoices();
      g.insert(g.begin() + 1, RadialChoice{"1/4", 1, {}});
      it.push_back(chips(s, "grid", std::move(g), [](P& p) -> int32_t& { return p.quantize.grid; }, 0));
      it.push_back(knob(s, "amount", "Amount", spec(0, 100, 100, "%"), [](P& p) -> int32_t& { return p.quantize.amount; }, 1));
      RadialBinding ends;
      ends.get = [s] { return s->params().quantize.ends ? 1.0 : 0.0; };
      ends.set = [s](double v) {
        if (s->params().quantize.ends == (v != 0.0)) return;
        s->params().quantize.ends = v != 0.0;
        s->preview();
      };
      it.push_back(RadialItem::toggle("ends", "Ends", std::move(ends), RadialPlace::below(1)));
      break;
    }
    case TransformKind::Span: {
      std::vector<RadialItem> legato, stacc, fixed, scale;
      legato.push_back(knob(s, "gap", "Gap", spec(0, 90, 0, "%"), [](P& p) -> int32_t& { return p.span.gap; }, 0));
      stacc.push_back(knob(s, "staccato", "Length", spec(5, 100, 50, "%"), [](P& p) -> int32_t& { return p.span.staccato; }, 0));
      fixed.push_back(knob(s, "fixed", "16ths", spec(1, 64, 2), [](P& p) -> int32_t& { return p.span.fixed; }, 0));
      scale.push_back(knob(s, "scale", "Scale", spec(10, 400, 100, "%"), [](P& p) -> int32_t& { return p.span.scale; }, 0));
      it.push_back(enumChips(s, "mode",
                         {{"Legato", 0, std::move(legato)}, {"Staccato", 1, std::move(stacc)}, {"Fixed", 2, std::move(fixed)},
                          {"Scale", 3, std::move(scale)}},
                         [](P& p) -> auto& { return p.span.mode; }, 0));
      break;
    }
    case TransformKind::Connect:
      it.push_back(chips(s, "rate", rateChoices(), [](P& p) -> int32_t& { return p.connect.rate; }, 0));
      it.push_back(knob(s, "density", "Density", spec(0, 100, 100, "%"), [](P& p) -> int32_t& { return p.connect.density; }, 1));
      seedItems(it, s, [](P& p) -> uint32_t& { return p.connect.seed; }, 1);
      break;
    case TransformKind::Velocity: {
      std::vector<RadialItem> ramp, random, comp;
      ramp.push_back(knob(s, "from", "From", spec(1, 127, 40), [](P& p) -> int32_t& { return p.velocity.from; }, 0));
      ramp.push_back(knob(s, "to", "To", spec(1, 127, 120), [](P& p) -> int32_t& { return p.velocity.to; }, 0));
      ramp.push_back(knob(s, "curve", "Curve", spec(-100, 100, 0), [](P& p) -> int32_t& { return p.velocity.curve; }, 0));
      random.push_back(knob(s, "range", "Range", spec(0, 127, 20), [](P& p) -> int32_t& { return p.velocity.range; }, 0));
      seedItems(random, s, [](P& p) -> uint32_t& { return p.velocity.seed; }, 0);
      comp.push_back(knob(s, "amount", "Amount", spec(-100, 100, 50, "%"), [](P& p) -> int32_t& { return p.velocity.amount; }, 0));
      it.push_back(enumChips(s, "mode", {{"Ramp", 0, std::move(ramp)}, {"Random", 1, std::move(random)}, {"Compress", 2, std::move(comp)}},
                         [](P& p) -> auto& { return p.velocity.mode; }, 0));
      break;
    }
    case TransformKind::Humanize:
      it.push_back(knob(s, "timing", "Timing", spec(0, 100, 20, "%"), [](P& p) -> int32_t& { return p.humanize.timing; }, 0));
      it.push_back(knob(s, "velocity", "Velocity", spec(0, 127, 10), [](P& p) -> int32_t& { return p.humanize.velocity; }, 0));
      it.push_back(knob(s, "length", "Length", spec(0, 100, 10, "%"), [](P& p) -> int32_t& { return p.humanize.length; }, 0));
      seedItems(it, s, [](P& p) -> uint32_t& { return p.humanize.seed; }, 1);
      break;
    case TransformKind::Reverse: break;
    case TransformKind::Invert:
      it.push_back(enumChips(s, "axis", {{"Middle", 0, {}}, {"Lowest", 1, {}}, {"Highest", 2, {}}},
                         [](P& p) -> auto& { return p.invert.axis; }, 0));
      break;
    case TransformKind::Time: {
      // The factor as one chip value: ÷2, ×2, ×3/2, ×2/3.
      static constexpr int32_t kNum[] = {1, 2, 3, 2}, kDen[] = {2, 1, 2, 3};
      RadialBinding b;
      b.get = [s] {
        const doc::ops::TimeParams& t = s->params().time;
        for (int32_t i = 0; i < 4; ++i)
          if (t.num == kNum[i] && t.den == kDen[i]) return static_cast<double>(i);
        return 1.0;
      };
      b.set = [s](double v) {
        const int32_t i = std::clamp(static_cast<int32_t>(std::lround(v)), 0, 3);
        doc::ops::TimeParams& t = s->params().time;
        if (t.num == kNum[i] && t.den == kDen[i]) return;
        t = {kNum[i], kDen[i]};
        s->preview();
      };
      it.push_back(RadialItem::chips("factor",
                                     {{"\xC3\xB7" "2", 0, {}}, {"\xC3\x97" "2", 1, {}}, {"\xC3\x97" "3/2", 2, {}}, {"\xC3\x97" "2/3", 3, {}}},
                                     std::move(b), RadialPlace::below(0)));
      break;
    }
    // TF.2: the generators (their range: the selected notes' span, else the loop brace; Replace off: added).
    case TransformKind::Rhythm:
      it.push_back(chips(s, "rate", rateChoices(), [](P& p) -> int32_t& { return p.rhythm.rate; }, 0));
      it.push_back(knob(s, "steps", "Steps", spec(1, 32, 16), [](P& p) -> int32_t& { return p.rhythm.steps; }, 1));
      it.push_back(knob(s, "pulses", "Pulses", spec(0, 32, 5), [](P& p) -> int32_t& { return p.rhythm.pulses; }, 1));
      it.push_back(knob(s, "rotation", "Rotate", spec(-32, 32, 0), [](P& p) -> int32_t& { return p.rhythm.rotation; }, 1));
      it.push_back(knob(s, "length", "Length", spec(5, 400, 50, "%"), [](P& p) -> int32_t& { return p.rhythm.length; }, 2));
      it.push_back(knob(s, "velocity", "Velocity", spec(1, 127, 90), [](P& p) -> int32_t& { return p.rhythm.velocity; }, 2));
      it.push_back(knob(s, "accent", "Accent", spec(0, 127, 20), [](P& p) -> int32_t& { return p.rhythm.accent; }, 2));
      it.push_back(boolToggle(s, "replace", "Replace", [](P& p) -> bool& { return p.generateReplace; }, 2));
      break;
    case TransformKind::Seed:
      it.push_back(chips(s, "rate", rateChoices(), [](P& p) -> int32_t& { return p.seed.rate; }, 0));
      it.push_back(knob(s, "density", "Density", spec(0, 100, 50, "%"), [](P& p) -> int32_t& { return p.seed.density; }, 1));
      it.push_back(knob(s, "low", "Low", spec(-48, 48, 0, "st"), [](P& p) -> int32_t& { return p.seed.low; }, 1));
      it.push_back(knob(s, "high", "High", spec(-48, 48, 7, "st"), [](P& p) -> int32_t& { return p.seed.high; }, 1));
      it.push_back(knob(s, "minLength", "Shortest", spec(1, 64, 1), [](P& p) -> int32_t& { return p.seed.minLength; }, 2));
      it.push_back(knob(s, "maxLength", "Longest", spec(1, 64, 2), [](P& p) -> int32_t& { return p.seed.maxLength; }, 2));
      it.push_back(knob(s, "minVelocity", "Softest", spec(1, 127, 60), [](P& p) -> int32_t& { return p.seed.minVelocity; }, 2));
      it.push_back(knob(s, "maxVelocity", "Loudest", spec(1, 127, 110), [](P& p) -> int32_t& { return p.seed.maxVelocity; }, 2));
      seedItems(it, s, [](P& p) -> uint32_t& { return p.seed.seed; }, 3);
      it.push_back(boolToggle(s, "replace", "Replace", [](P& p) -> bool& { return p.generateReplace; }, 3));
      break;
    case TransformKind::Stacks: {
      std::vector<RadialItem> custom;
      custom.push_back(knob(s, "a", "+A", spec(-24, 24, 2, "st"), [](P& p) -> int32_t& { return p.stacks.a; }, 0));
      custom.push_back(knob(s, "b", "+B", spec(-24, 24, 4, "st"), [](P& p) -> int32_t& { return p.stacks.b; }, 0));
      custom.push_back(knob(s, "c", "+C", spec(-24, 24, 0, "st"), [](P& p) -> int32_t& { return p.stacks.c; }, 0));
      it.push_back(enumChips(s, "stack", {{"Triad", 0, {}}, {"Seventh", 1, {}}, {"Custom", 2, std::move(custom)}},
                             [](P& p) -> auto& { return p.stacks.stack; }, 0));
      it.push_back(chips(s, "rate", rateChoices(), [](P& p) -> int32_t& { return p.stacks.rate; }, 1));
      it.push_back(knob(s, "walk", "Walk", spec(-12, 12, 0, "st"), [](P& p) -> int32_t& { return p.stacks.walk; }, 2));
      it.push_back(knob(s, "inversion", "Inversion", spec(0, 3, 0), [](P& p) -> int32_t& { return p.stacks.inversion; }, 2));
      it.push_back(knob(s, "gate", "Gate", spec(5, 100, 100, "%"), [](P& p) -> int32_t& { return p.stacks.gate; }, 2));
      it.push_back(knob(s, "velocity", "Velocity", spec(1, 127, 90), [](P& p) -> int32_t& { return p.stacks.velocity; }, 2));
      it.push_back(boolToggle(s, "spread", "Spread", [](P& p) -> bool& { return p.stacks.spread; }, 3));
      it.push_back(boolToggle(s, "replace", "Replace", [](P& p) -> bool& { return p.generateReplace; }, 3));
      break;
    }
  }
  return it;
}

}  // namespace

ui::RadialMenu* openTransformPopover(ViewContext& ctx, ui::Widget& from, TransformKind kind, float atX, TransformHost host) {
  if (host.targets.empty()) return nullptr;
  const ui::IRect around = host.around;
  auto s = std::make_shared<Session>(ctx, std::move(host), kind);
  std::vector<RadialItem> items = controlsOf(s);
  int8_t last = 0;
  for (const RadialItem& i : items) last = std::max<int8_t>(last, static_cast<int8_t>(i.place.row + 1));
  items.push_back(RadialItem::leaf("apply", "Apply " + s->name()));
  items.back().place = RadialPlace::below(last);
  items.push_back(RadialItem::leaf("cancel", "Cancel"));
  items.back().place = RadialPlace::below(last);
  // BR17.A2 (ticket 2026-12-17_22-04-50): the popover sits ABOVE the notes it acts on (below when there is no room
  // above, beside them when neither fits: ui::RadialMenu bands), row 0 nearest the notes.
  for (RadialItem& i : items) {
    i.place.side = RadialPlace::Side::Top;
    for (RadialItem& c : i.chips_) c.place.side = RadialPlace::Side::Top;
  }
  ui::RadialMenuOptions o;
  o.layout = ui::RadialLayout::Bands;
  o.bandX = atX;
  o.enterKey = "apply";
  o.enterAlso = 'q';  // BR17.A: Q applies, as Enter
  o.keyHook = transportKeys(ctx);
  o.note = [s] { return s->note; };
  auto menu = std::make_shared<ui::RadialMenu*>(nullptr);
  o.onClosed = [s, menu] {
    if (*menu && (*menu)->pickedKey() == "apply") s->apply();
    else s->cancel();
  };
  ui::RadialMenu* m = ui::openRadialMenu(from, around, std::move(items), std::move(o));
  *menu = m;
  if (!m) return nullptr;
  s->preview();  // the transform shows at once
  m->refresh();
  return m;
}

namespace {

// One transform applied at once to the host's notes (one undo step): the inner ring's actions and Ctrl+Shift+Q. The
// notes the edit leaves selected become the host's notes (their keys change with their starts), so it can run again.
bool applyNow(ViewContext& ctx, TransformHost& host, const TransformParams& t) {
  if (host.targets.empty()) return false;
  const std::optional<Grid> g = host.grid ? host.grid() : std::nullopt;
  const std::vector<doc::ops::TransformTarget> targets = targetsOf(host);
  const std::string name(doc::ops::transformName(t.kind));
  const doc::ops::EditResult e = doc::ops::transformClips(*ctx.doc(), ctx.store().ids(), targets, t, g ? &*g : nullptr);
  if (!e) {
    ctx.setStatus(name + ": " + e.error().message);
    return false;
  }
  if (e->empty()) {
    ctx.setStatus(name + ": " + whyNothing(t.kind));
    return true;
  }
  if (const Status s = ctx.store().dispatch(e->command); !s) {
    ctx.setStatus(name + ": " + s.error().message);
    return false;
  }
  if (!host.targets.front().notes.empty() && e->noteClip.track == host.targets.front().clip.track && e->noteClip.clip == host.targets.front().clip.clip) host.targets.front().notes = e->notes;
  if (host.adopt) host.adopt(*e);
  return true;
}

}  // namespace

ui::RadialMenu* openTransformMenu(ViewContext& ctx, ui::Widget& from, ui::Vec2 at, TransformHost host) {
  if (host.targets.empty()) return nullptr;
  std::vector<RadialItem> items;
  items.reserve(std::size(kMenuOrder) + std::size(kQuick) + 1);
  for (const TransformKind k : kMenuOrder) {
    std::string label(doc::ops::transformName(k));
    if (k == TransformKind::Time || k == TransformKind::Invert) label += "\xE2\x80\xA6";  // (its one-click form: the inner ring)
    items.push_back(RadialItem::leaf(transformKey(k), std::move(label)).withInfo(infoOf(k)));
  }
  // TF.2: the generators, one category (its ring opens on hover / click).
  {
    std::vector<RadialItem> gen;
    for (const TransformKind k : kGenerators)
      gen.push_back(RadialItem::leaf(transformKey(k), std::string(doc::ops::transformName(k))).withInfo(infoOf(k)));
    items.push_back(RadialItem::category("Generate", std::move(gen))
                        .withInfo("Makes new notes over the selected notes' range, or the clip's loop: a rhythm, random notes, chords."));
  }
  // BR17.A: the one-shot actions on the inner ring.
  for (const QuickAction& q : kQuick) items.push_back(RadialItem::action(q.key, q.label, q.info, RadialPlace::inner()));
  ui::RadialMenuOptions o;
  if (const std::optional<TransformKind> last = transformMemory(ctx).last) o.current = transformKey(*last);
  const std::string centre = "Transform\n" + host.what;
  o.centreText = [centre] { return centre; };
  // BR17.A2: the ring keeps clear of the notes (above them, else below / beside); Space plays while it is open.
  if (host.around.w > 2 || host.around.h > 2) o.avoid = host.around;
  o.keyHook = transportKeys(ctx);
  // Picking opens the popover from the same opener (it is alive while its menu picks: host.alive guards a later one).
  auto shared = std::make_shared<TransformHost>(std::move(host));
  o.onPick = [&ctx, w = &from, shared, at](std::string_view key) {
    if (shared->alive && !shared->alive()) return;  // the opener went
    for (const TransformKind k : kMenuOrder)
      if (transformKey(k) == key) (void)openTransformPopover(ctx, *w, k, at.x, std::move(*shared));
    for (const TransformKind k : kGenerators)
      if (transformKey(k) == key) (void)openTransformPopover(ctx, *w, k, at.x, std::move(*shared));
  };
  o.onAction = [&ctx, shared](std::string_view key) {
    if (shared->alive && !shared->alive()) return;
    for (const QuickAction& q : kQuick) {
      if (key != q.key) continue;
      TransformParams t = transformMemory(ctx).params;
      t.kind = q.kind;
      if (q.kind == TransformKind::Invert) t.invert.axis = doc::ops::InvertParams::Axis::Middle;
      if (q.kind == TransformKind::Time) t.time = {q.num, q.den};
      if (q.kind == TransformKind::Span) {
        t.span.mode = doc::ops::SpanParams::Mode::Legato;
        t.span.gap = 0;
      }
      if (!applyNow(ctx, *shared, t)) return;
      TransformMemory& mem = transformMemory(ctx);  // Ctrl+Shift+Q repeats it
      mem.params = t;
      mem.last = q.kind;
    }
  };
  return ui::openRadialMenu(from, ui::IRect{static_cast<int32_t>(std::lround(at.x)) - 1, static_cast<int32_t>(std::lround(at.y)) - 1, 2, 2},
                            std::move(items), std::move(o));
}

bool repeatTransform(ViewContext& ctx, const TransformHost& host) {
  const TransformMemory& mem = transformMemory(ctx);
  if (!mem.last) {
    ctx.setStatus("Transform: none applied yet (Ctrl+Q opens the transforms)");
    return false;
  }
  if (host.targets.empty()) return false;
  TransformParams t = mem.params;
  t.kind = *mem.last;
  TransformHost h = host;
  return applyNow(ctx, h, t);
}

}  // namespace pq::views
