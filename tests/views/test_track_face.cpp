// IS: the track node of the circuit view (project_patch/track_face.h) and the clip drawing it shares with the lanes (clip_miniature.h): in a
// canvas of its own beside a real shell; every press is a pointer event of that canvas.

#include <doctest/doctest.h>

#include <algorithm>
#include <memory>
#include <string>
#include <vector>

#include "../../src/views/src/arrangement/internal.h"
#include "../../src/views/src/mixer/internal.h"
#include "../../src/views/src/project_patch/clip_miniature.h"
#include "../../src/views/src/project_patch/track_face.h"
#include "pq/document/model.h"
#include "pq/views/circuit/circuit_canvas.h"
#include "pq/views/circuit/circuit_scene.h"
#include "pq/views/meta/meta_face.h"
#include "tracks_fixture.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using namespace pq::views::project_patch;
using circuit::CircuitCanvas;

namespace {

constexpr Vec2 kMute{178.0f, 11.0f}, kSolo{197.0f, 11.0f}, kArm{216.0f, 11.0f}, kClip{116.0f, 55.0f}, kName{60.0f, 11.0f};
constexpr float kX = 100.0f, kY = 60.0f;  // the node's place

struct Node {
  vtest::TracksFixture f;
  TestDriver c{600, 300};
  CircuitCanvas* canvas = nullptr;
  doc::TrackId id;
  std::vector<doc::ClipRef> opened;

  explicit Node(const char* track, bool withArrangement = true, float scale = 1.0f) {
    c.resize(600, 300, scale);
    REQUIRE(c.enableGpu().ok());  // (nothing is painted without the fonts, and the node reads the song when it paints)
    id = f.id(track);
    canvas = &c.setRoot<CircuitCanvas>();
    canvas->panelMaker = [this, withArrangement](const circuit::SceneFace& s) {
      TrackFaceHooks h;
      if (withArrangement) h.arrangement = [this] { return f.arr; };
      h.openClip = [this](const doc::ClipRef& r) { opened.push_back(r); };
      return makeTrackFace(f.ctx, doc::TrackId{s.owner}, std::move(h));
    };
    auto sc = std::make_shared<circuit::CircuitScene>();
    sc->specs.emplace_back();
    circuit::SceneNode n;
    n.x = kX, n.y = kY, n.w = kTrackNodeW, n.h = kTrackNodeH, n.node = 0;
    sc->nodes.push_back(n);
    sc->faces.push_back({0, nullptr, "track", id.value, true});
    circuit::indexScene(*sc);
    canvas->setScene(std::move(sc), false);
    canvas->setView({0.0, 0.0, 1.0});
    REQUIRE(canvas->panelCount() == 1);
    settle();
  }
  ~Node() { c.tree().setRoot(std::make_unique<Widget>()); }  // the face before what it looks at

  Face& face() const { return canvas->panelAt(0); }
  Vec2 at(Vec2 p) const { return canvas->toDevice({kX + p.x, kY + p.y}); }
  void settle() { c.advance(0.5); }
  uint64_t framesIn(double seconds) {
    const uint64_t before = c.framesDrawn();
    c.advance(seconds);
    return c.framesDrawn() - before;
  }
  const doc::Track& track() const { return *doc::findTrackPtr(*f.ctx.doc(), id); }
  Ticks bar(int64_t n) const { return f.ctx.doc()->timeline->sigMap.barToTicks(n - 1); }  // as the rulers count
  // What the info view says of the miniature under the pointer.
  InfoText clipInfo() {
    c.move(at(kClip));
    c.step();
    return canvas->info();
  }
  bool says(std::string_view title, std::string_view range) {
    const InfoText t = clipInfo();
    INFO(t.title << " / " << t.body);
    CHECK(t.title == title);
    CHECK(t.body.starts_with(range));
    return t.title == title;
  }
};

}  // namespace

TEST_CASE("track node: M, S and record arm do what the track header's buttons do") {
  Node n("Bass");
  const size_t steps = n.f.history();
  const auto now = [&]() -> const doc::Track& { return n.track(); };
  n.c.click(n.at(kMute));
  CHECK(now().mixer.mute);
  CHECK(n.f.history() == steps + 1);
  n.c.click(n.at(kMute));
  CHECK(!now().mixer.mute);

  const doc::TrackId drums = n.f.id("Drums");
  n.c.click(n.at(kSolo));
  CHECK(now().mixer.solo);
  REQUIRE(n.f.ctx.mixer() != nullptr);
  REQUIRE(n.f.ctx.mixer()->apply(n.f.ctx.pressSolo({&drums, 1}, false), "Solo"));
  CHECK(!now().mixer.solo);
  n.c.click(n.at(kSolo), mod::kCtrl);  // beside the other
  CHECK(now().mixer.solo);
  CHECK(n.f.track("Drums").mixer.solo);
  n.c.click(n.at(kSolo));  // soloed: this one out, the other stays
  CHECK(!now().mixer.solo);
  CHECK(n.f.track("Drums").mixer.solo);

  n.c.click(n.at(kArm));
  CHECK(now().mixer.arm);
  n.c.click(n.at(kArm));
  CHECK(!now().mixer.arm);
  CHECK(n.opened.empty());
}

TEST_CASE("track node: M takes every selected track along") {
  Node n("Bass");
  n.f.click("Drums");
  n.f.click("Bass", mod::kCtrl);
  REQUIRE(n.f.selected() == "Drums, Bass");
  const size_t steps = n.f.history();
  n.c.click(n.at(kMute));
  CHECK(n.f.track("Bass").mixer.mute);
  CHECK(n.f.track("Drums").mixer.mute);
  CHECK(n.f.history() == steps + 1);
}

TEST_CASE("track node: a press beside the buttons is the canvas's, a double-click on the clip opens it") {
  Node n("Bass");
  const size_t steps = n.f.history();
  for (const Vec2 p : {kClip, kName}) {
    n.canvas->clearSelection();
    n.c.advance(1.0);  // (no double-click of two single ones)
    n.c.click(n.at(p));
    CHECK(n.canvas->nodeSelected(0));
  }
  CHECK(n.opened.empty());
  n.c.advance(1.0);
  n.c.doubleClick(n.at(kName));
  CHECK(n.opened.empty());
  n.c.advance(1.0);
  n.c.doubleClick(n.at(kClip));
  REQUIRE(n.opened.size() == 1);
  CHECK(n.opened[0].track == n.id);
  CHECK(n.opened[0].clip == n.track().clips[0].id);
  CHECK(n.f.history() == steps);
}

TEST_CASE("track node: the clip that plays; standing still the one at the insert marker, else the first") {
  Node n("Riser");  // two clips, bars 7 - 9 and 15 - 17
  REQUIRE(n.track().clips.size() == 2);
  const std::string first = n.track().clips[0].name(), second = n.track().clips[1].name();
  n.says(first, "bar 7 – 9");
  n.f.ctx.setStartMarker(n.bar(15));
  n.settle();
  n.says(second, "bar 15 – 17");
  n.f.ctx.setStartMarker(n.bar(11));  // between them
  n.settle();
  n.says(first, "bar 7 – 9");
  n.f.ctx.play();  // from there: the next one to come
  n.settle();
  n.says(second, "bar 15 – 17");
  n.f.port.setPlayheadTick(n.bar(8));  // (a jump back)
  n.settle();
  n.says(first, "bar 7 – 9");
  n.f.port.setPlayheadTick(n.bar(40));  // past the last: it stays
  n.settle();
  n.says(second, "bar 15 – 17");
  n.c.advance(1.0);
  n.c.doubleClick(n.at(kClip));  // what is seen is what opens
  REQUIRE(n.opened.size() == 1);
  CHECK(n.opened[0].clip == n.track().clips[1].id);
}

TEST_CASE("track node: shownClip's answer holds over all of the stretch it names") {
  vtest::TracksFixture f;
  arrangement::Model& m = f.arr->model();
  for (const char* name : {"Drums", "Bass", "Piano", "Strings", "Riser"}) {
    const doc::Track& t = f.track(name);
    INFO(name);
    REQUIRE(!t.clips.empty());
    const Ticks end = t.clips.back().end() + 4 * kPpq;
    for (const bool playing : {false, true}) {
      int pieces = 0;
      for (Ticks at = 0; at < end; ++pieces) {
        REQUIRE(pieces < 200);
        const ShownClip s = shownClip(&m, t, at, playing);
        REQUIRE(s.index < t.clips.size());
        CHECK(s.start == t.clips[s.index].start());
        CHECK(s.end == t.clips[s.index].end());
        CHECK(s.under == (at >= s.start && at < s.end));
        REQUIRE(s.from <= at);
        REQUIRE(s.to > at);
        const Ticks to = std::min(s.to, end);
        for (const Ticks x : {at + (to - at) / 3, to - 1}) {
          const ShownClip o = shownClip(&m, t, x, playing);
          CHECK(o.index == s.index);
          CHECK(o.under == s.under);
        }
        at = to;
      }
    }
  }
  doc::Track none;
  none.kind = doc::TrackKind::Midi;
  CHECK(shownClip(&m, none, 0, true).index == ShownClip::kNone);
}

TEST_CASE("track node: standing still nothing runs; playing, a frame only when the playhead's column moved") {
  Node n("Bass");  // bars 1 - 5 first: 216 px
  CHECK(!n.canvas->animatingFaces());
  CHECK(n.framesIn(2.0) == 0);
  CHECK(n.c.runLoop(1.0).frames == 0);

  n.f.ctx.play();  // from the marker: the line is where it was, in the playhead's colour now
  CHECK(n.framesIn(0.5) >= 1);
  CHECK(n.canvas->animatingFaces());
  const doc::ClipSlot& clip = n.track().clips[0];
  const Ticks column = (clip.end() - clip.start()) / 216;
  n.f.port.setPlayheadTick(clip.start() + 100 * column + column / 4);
  n.settle();
  CHECK(n.framesIn(0.5) == 0);
  n.f.port.setPlayheadTick(clip.start() + 100 * column + column / 2);  // the same column
  CHECK(n.framesIn(0.5) == 0);
  n.f.port.setPlayheadTick(clip.start() + 101 * column + column / 2);
  CHECK(n.framesIn(0.5) == 1);

  // What it asks to have painted again: the old column and the new one, each a pixel wide (and the position, at another sixteenth).
  Face& f = n.face();
  std::vector<Rect> moved;
  n.f.port.setPlayheadTick(clip.start() + 102 * column + column / 2);
  REQUIRE(f.frameTick());
  REQUIRE(f.movedRects(moved));
  REQUIRE(moved.size() >= 2);
  REQUIRE(moved.size() <= 3);
  for (size_t i = 0; i < 2; ++i) CHECK(moved[i].x1 - moved[i].x0 == doctest::Approx(1.0f));
  CHECK(moved[1].x0 - moved[0].x0 == doctest::Approx(1.0f));
  CHECK(!f.frameTick());
  moved.clear();
  n.f.port.setPlayheadTick(n.track().clips[1].start());  // another clip: all of it
  REQUIRE(f.frameTick());
  CHECK(!f.movedRects(moved));
  CHECK(moved.empty());

  n.f.ctx.stopButton();
  n.settle();
  CHECK(!n.canvas->animatingFaces());
  CHECK(n.framesIn(1.0) == 0);
}

TEST_CASE("track node: far out it stands still, off the screen it is nothing: neither follows the playhead") {
  Node n("Bass");
  n.f.ctx.play();
  n.settle();
  REQUIRE(n.canvas->animatingFaces());
  const size_t steps = n.f.history();

  n.canvas->setView({0.0, 0.0, 0.25});  // 58 px
  n.settle();
  CHECK(!n.canvas->animatingFaces());
  n.f.port.setPlayheadTick(n.bar(6));
  CHECK(n.framesIn(0.5) == 0);
  n.c.click(n.at(kMute));  // no buttons there: a press takes the node
  CHECK(n.f.history() == steps);
  CHECK(n.canvas->nodeSelected(0));

  n.canvas->setView({0.0, 0.0, 0.27});  // 62.6 px: it follows again, from the position of now
  n.settle();
  CHECK(n.canvas->animatingFaces());
  n.canvas->setView({0.0, 0.0, 1.0});
  n.settle();
  n.says(n.track().clips[1].name(), "bar 5 – 9");

  n.canvas->setView({5000.0, 0.0, 1.0});
  n.settle();
  CHECK(!n.canvas->animatingFaces());
  n.f.port.setPlayheadTick(n.bar(2));
  CHECK(n.framesIn(0.5) == 0);
}

TEST_CASE("track node: how small is small goes by the interface's scale") {
  Node n("Bass", true, 2.0f);
  const Face& f = n.face();
  CHECK(f.hitTest(kMute, 59.0f * 2.0f / kTrackNodeW) == Face::kFrame);
  CHECK(f.hitTest(kMute, 61.0f * 2.0f / kTrackNodeW) == kTrackActivator);
}

TEST_CASE("track node: the notes are drawn; without an arrangement the clip's body alone") {
  Node with("Bass"), without("Bass", false);
  for (Node* n : {&with, &without}) {
    n->canvas->markDirty();
    REQUIRE(n->c.step());
  }
  CHECK(with.c.drawList().vertices().size() > without.c.drawList().vertices().size());
}

TEST_CASE("track node: an edit of the track shows at once, also one made while it was small") {
  Node n("Riser");
  SUBCASE("full size") {}
  SUBCASE("small meanwhile") {
    n.canvas->setView({0.0, 0.0, 0.2});
    n.settle();
  }
  REQUIRE(n.f.ctx.store().dispatch(doc::RemoveClip{{n.id, n.track().clips[0].id}}).ok());
  n.canvas->markDirty();  // (as the project patch view does on every edit)
  n.settle();
  n.canvas->setView({0.0, 0.0, 1.0});
  n.settle();
  REQUIRE(n.track().clips.size() == 1);
  n.says(n.track().clips[0].name(), "bar 15 – 17");
}

TEST_CASE("track node: the pins are the graph's ports, and the face puts them where it says") {
  const std::span<const TrackPin> notes = trackPins(doc::TrackKind::Midi), audio = trackPins(doc::TrackKind::Audio);
  REQUIRE(notes.size() == 1 + std::size(doc::kNoteOutputs));
  CHECK(notes[0].port == "notes");
  CHECK(notes[0].always);
  for (size_t i = 1; i < notes.size(); ++i) {
    CHECK(doc::findNoteOutput(notes[i].port) != nullptr);
    CHECK(notes[i].y > notes[i - 1].y);
    CHECK(notes[i].y < kTrackNodeH);
    CHECK(!trackPinShown(notes[i], false, false, false));
    CHECK(trackPinShown(notes[i], true, false, false));
    CHECK(trackPinShown(notes[i], false, true, false));
    CHECK(trackPinShown(notes[i], false, false, true));
  }
  REQUIRE(audio.size() == 1);
  CHECK(audio[0].port == "out");
  CHECK(trackPinShown(audio[0], false, false, false));
  Node n("Bass");
  for (size_t i = 0; i < notes.size(); ++i) CHECK(n.face().outputY(i, notes.size()) == notes[i].y);
}
