// BR.AL (ticket 2026-12-16_16-26-17; docs/plans/BR16.md "BR.AL"; lower.h "Modulation wires", wire_depth.h): a note's Hz
// into a knob INSIDE the instrument (a member of its voice context) modulates per voice, each voice by its own note:
// keytracking. The user's cable ran from the Basic Synth's In (the instrument group's In: the note) onto its Envelope's
// Release; it was Inactive (an instrument group's In gave a param nothing), and a Depth cable from a Hz source was
// normalised as ±1 (a 220 Hz note pinned the knob). Now:
//   reads    an instrument group's In into a knob is the note's Hz (as into a frequency input or an atom block);
//   pitch    a Hz source (that In, the track's note output "hz") declares a PITCH range — ±5 octaves around middle C,
//            in cents (wire_depth.h kPitchOctaves) — and a new cable from it into a knob is Depth, bipolar, at 50 %;
//   voices   a two-note chord (low, high) renders as the sum of the two notes alone (each voice its own release) and
//            the high note's tail is longer than the low note's (depth +); without the cable they are equal.
// Through the real ProjectLink (lowering, interpreter; the In form also the JIT).
#include <doctest/doctest.h>

#include <algorithm>
#include <cmath>
#include <string>
#include <vector>

#include "playback_fixture.h"
#include "pq/app/project_link.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_tracks.h"
#include "pq/document/modules_effects.h"
#include "pq/document/store.h"
#include "pq/document/wire_depth.h"

using namespace pq;
using namespace pq::doc;

namespace {

constexpr double kRate = 48000.0;
constexpr Ticks kBeat = kPpq;  // 0.5 s at 120 BPM

struct Synth {
  DocumentStore store;
  TrackId track;
  DeviceId group, envelope;
  Synth() {
    auto t = ops::createTrack(*store.current(), store.ids(), TrackKind::Midi);
    run(t);
    track = t->tracks.at(0);
    for (const DevicePtr& d : findTrackPtr(*store.current(), track)->devices) {
      if (d->name == kDefaultInstrumentName) group = d->id;
      if (d->patch == "meta:envelope") envelope = d->id;
    }
    REQUIRE(group.valid());
    REQUIRE(envelope.valid());
  }
  void run(const ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(store.dispatch(e->command).ok());
  }
  // A cable onto the Envelope's Release as the user draws one (ops::connect: the default law).
  const Wire& cable(bool fromIn) {
    Wire w;
    if (fromIn) {
      w.from = group;
      w.port = std::string(kGroupInPort);
    } else {
      w.noteSource = track;
      w.port = "hz";
    }
    w.to = envelope;
    w.param = "release";
    run(ops::connect(*store.current(), store.ids(), w));
    const Wire* made = nullptr;
    for (const Wire& x : wiresOf(*store.current()))
      if (x.to == envelope && x.param == "release") made = &x;
    REQUIRE(made != nullptr);
    return *made;
  }
  // Notes of degrees `ds` (12-EDO from middle C) together, 1 beat long, on a fresh clip.
  void notes(const std::vector<int32_t>& ds) {
    const Track* t = findTrackPtr(*store.current(), track);
    if (!t->clips.empty()) REQUIRE(store.dispatch(RemoveClip{ClipRef{track, t->clips.front().id}}).ok());
    std::vector<Note> n;
    for (const int32_t d : ds) n.push_back(playback_fixture::note(store.ids(), 0, kBeat, d));
    REQUIRE(store.dispatch(AddClip{track, playback_fixture::clip(store.ids(), 0, 8 * kBeat, n, "Keys")}).ok());
  }
  std::vector<float> render(bool jit = false) const {
    app::LinkConfig c;
    c.compileThread = false;
    c.sleepAfterMs = 0.0f;
    c.jit = jit;
    c.sampleRate = kRate;
    auto l = app::ProjectLink::create(c, store.current());
    REQUIRE_MESSAGE(l.ok(), (l.ok() ? std::string() : l.error().message));
    app::ProjectLink& link = **l;
    if (jit) REQUIRE(link.waitForJit(180.0));
    link.flush();
    engine::BufferSink sink;
    auto st = link.renderOffline(0, static_cast<uint64_t>(8.0 * kRate), sink);
    REQUIRE_MESSAGE(st.ok(), (st.ok() ? std::string() : st.error().message));
    CHECK(link.lastError().empty());
    REQUIRE(sink.channels.size() == 2);
    return sink.channels[0];
  }
};

// Seconds after the note-off (0.5 s) until the output stays below −60 dB of its peak.
double tail(const std::vector<float>& x) {
  float peak = 0.0f;
  for (const float v : x) peak = std::max(peak, std::fabs(v));
  REQUIRE(peak > 0.0f);
  size_t last = 0;
  for (size_t i = 0; i < x.size(); ++i)
    if (std::fabs(x[i]) > peak * 1e-3f) last = i;
  REQUIRE(last + 1 < x.size());  // it ended inside the render
  return static_cast<double>(last) / kRate - 0.5;
}

double worstDiff(const std::vector<float>& a, const std::vector<float>& b) {
  double w = 0.0;
  for (size_t i = 0; i < a.size(); ++i) w = std::max(w, std::fabs(static_cast<double>(a[i]) - b[i]));
  return w;
}

constexpr int32_t kLow = -27, kHigh = 21;  // 55 Hz and 880 Hz (A1, A5)

}  // namespace

TEST_CASE("BR.AL keytracking: a note's Hz into the Envelope's Release inside the instrument is per voice (In and the note "
          "output; a chord = its notes alone; higher notes ring longer)") {
  // Without a cable both notes ring the same release.
  {
    Synth s;
    s.notes({kLow});
    const double low = tail(s.render());
    s.notes({kHigh});
    const double high = tail(s.render());
    CHECK(std::fabs(high - low) < 0.01);
  }
  for (const bool fromIn : {true, false}) {
    CAPTURE(fromIn);
    Synth s;
    const Wire& w = s.cable(fromIn);
    // A Hz source declares a pitch range: the new cable is Depth, bipolar (centred on middle C), 50 %.
    CHECK(w.law == WireLaw::Depth);
    CHECK(w.bipolar);
    CHECK(w.amount == kDefaultWireAmount);
    CHECK(declaredRange(*s.store.current(), w).pitch);
    s.notes({kLow});
    const std::vector<float> low = s.render();
    s.notes({kHigh});
    const std::vector<float> high = s.render();
    s.notes({kLow, kHigh});
    const std::vector<float> chord = s.render();
    MESSAGE("tails: low " << tail(low) << " s, high " << tail(high) << " s");
    CHECK(tail(high) > tail(low) * 1.5);  // the high note's release is longer (depth +)
    // Each voice by its own note: the chord is the two notes alone, summed (a reduced value — the newest note's —
    // would give both voices one release).
    std::vector<float> sum(low.size());
    for (size_t i = 0; i < sum.size(); ++i) sum[i] = low[i] + high[i];
    CHECK(worstDiff(chord, sum) < 1e-5);
    if (fromIn) CHECK(worstDiff(s.render(true), chord) < 1e-4);  // the JIT plays it as the interpreter
  }
}

// BR22.C (ticket 2026-12-21_23-03-38): the note's Hz through a VCA onto a Delay's Time, outside the instrument. The VCA's
// output was no pitch (±1: the time stood at its 5 s end whatever was played) and, directly or through it, the pitch was 0 Hz
// between the notes (the time fell to 0 with the voice: the echo was cut off). Heard here as when the echo comes.
TEST_CASE("BR22.C: a note's Hz through a VCA onto a Delay's Time: the echo comes at the time the depth law says, per octave, "
          "held after the note; a chord's is its newest note's") {
  for (const bool vca : {true, false}) {
    CAPTURE(vca);
    Synth s;
    auto add = [&](const char* id, uint32_t slot) {
      auto e = slot == 0 ? ops::addDevice(*s.store.current(), s.store.ids(), s.track, id, DeviceKind::AudioEffect)
                         : ops::addDevice(*s.store.current(), s.store.ids(), s.track, id, DeviceKind::AudioEffect, ops::kOffPath);
      s.run(e);
      return e->devices.at(0);
    };
    const DeviceId delay = add("module:delay_tap", 0), amp = add("module:vca", 1);
    DeviceId time;
    for (const DevicePtr& d : findTrackPtr(*s.store.current(), s.track)->devices)
      if (d->group == delay && d->name == "Time") time = d->id;
    REQUIRE(time.valid());
    Wire hz;
    hz.noteSource = s.track;
    hz.port = "hz";
    if (vca) {
      hz.to = amp;
      s.run(ops::connect(*s.store.current(), s.store.ids(), hz));
      Wire on;
      on.from = amp;
      on.to = time;
      on.param = std::string(kValueParam);
      s.run(ops::connect(*s.store.current(), s.store.ids(), on));
    } else {
      hz.to = time;
      hz.param = std::string(kValueParam);
      s.run(ops::connect(*s.store.current(), s.store.ids(), hz));
    }
    const Wire* cable = nullptr;
    for (const Wire& w : wiresOf(*s.store.current()))
      if (w.to == time) cable = &w;
    REQUIRE(cable != nullptr);
    CHECK(cable->law == WireLaw::Depth);
    CHECK(cable->bipolar);
    CHECK(cable->amount == kDefaultWireAmount);
    CHECK(declaredRange(*s.store.current(), *cable).pitch);
    const Device& t = *findDevice(*s.store.current(), time).device;
    const double knob = t.param(kValueParam) != nullptr ? t.param(kValueParam)->value : t.defaultPosition.value_or(0.0);
    auto echo = [&](const std::vector<int32_t>& ds, bool jit) {  // seconds from the second note to its echo
      const Track* tr = findTrackPtr(*s.store.current(), s.track);
      if (!tr->clips.empty()) REQUIRE(s.store.dispatch(RemoveClip{ClipRef{s.track, tr->clips.front().id}}).ok());
      std::vector<Note> n{playback_fixture::note(s.store.ids(), 0, kBeat / 2, ds.back())};
      for (const int32_t d : ds) n.push_back(playback_fixture::note(s.store.ids(), 8 * kBeat, kBeat / 2, d));
      REQUIRE(s.store.dispatch(AddClip{s.track, playback_fixture::clip(s.store.ids(), 0, 16 * kBeat, n, "Keys")}).ok());
      const std::vector<float> x = s.render(jit);
      const auto from = static_cast<size_t>(4.0 * kRate);
      for (size_t i = from; i < x.size(); ++i)
        if (std::fabs(x[i]) > 0.02f) return static_cast<double>(i - from) / kRate;
      return -1.0;
    };
    auto expected = [&](int32_t degree) {
      return dsp::evalCurveUnits(*t.curve(kValueParam), knob + kDefaultWireAmount * degree / (12.0 * kPitchOctaves));
    };
    for (const int32_t d : {-12, 0, 12}) {
      CAPTURE(d);
      const double at = echo({d}, vca && d == 12);
      MESSAGE("degree " << d << ": echo after " << at << " s, the law says " << expected(d));
      CHECK(at == doctest::Approx(expected(d)).epsilon(0.01));
    }
    CHECK(echo({0, 12}, false) == doctest::Approx(expected(12)).epsilon(0.01));
  }
}
