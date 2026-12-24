// BR25.B: tracks selected by their headers: Shift+click takes all from the one clicked before to this one, Ctrl+click one more or less
// (the arrangement's headers and the mixer's strips alike), what Ctrl+D, C, X, V and Delete then act on, and how it looks.
// (The names in the Visualizer: test_visualizer_follow.cpp.)

#include <algorithm>
#include <cstdlib>

#include "pq/document/audio_in.h"
#include "pq/document/edit_tracks.h"
#include "pq/ui/image.h"
#include "pq/ui/overlay.h"
#include "pq/ui/theme.h"
#include "pq/views/mixer/mixer.h"
#include "tracks_fixture.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using vtest::TracksFixture;

namespace {
constexpr Ticks kBar = kTicksPerWhole;
}

// ---- which tracks (2026-12-23_23-17-48) ----------------------------------------------------------------------------------

TEST_CASE("track selection (BR25.B): Shift+click selects all tracks between, from the one clicked before; Ctrl+click one more or less") {
  TracksFixture f;
  f.click("Bass");
  CHECK(f.selected() == "Bass");
  f.click("Pads", mod::kShift);
  CHECK(f.selected() == "Bass, Keys, Piano, Pads");
  f.click("Piano", mod::kShift);  // still from Bass
  CHECK(f.selected() == "Bass, Keys, Piano");
  f.click("Drums", mod::kShift);  // and up from it
  CHECK(f.selected() == "Drums, Bass");
  f.click("Strings", mod::kCtrl);
  CHECK(f.selected() == "Drums, Bass, Strings");
  f.click("Bass", mod::kCtrl);
  CHECK(f.selected() == "Drums, Strings");
  // From the one Ctrl clicked last, if it is still selected; else from the first selected one.
  f.click("Piano", mod::kShift);
  CHECK(f.selected() == "Drums, Bass, Keys, Piano");
  f.click("Strings");
  f.click("Piano", mod::kCtrl);
  f.click("Bass", mod::kShift);
  CHECK(f.selected() == "Bass, Keys, Piano");
  // Shift with Ctrl adds the range to what there is.
  f.click("Drums");
  f.click("Piano", mod::kCtrl);
  f.click("Strings", mod::kShift | mod::kCtrl);
  CHECK(f.selected() == "Drums, Piano, Pads, Strings");
  // None before: that one. A plain click: one.
  f.arr->clearSelection();
  f.click("Bass", mod::kShift);
  CHECK(f.selected() == "Bass");
  f.click("Keys");
  CHECK(f.selected() == "Keys");
  CHECK(f.history() == 0);
}

TEST_CASE("track selection (BR25.B): a folded group stands for what is in it") {
  TracksFixture f;
  f.arr->toggleFold(f.id("Keys"));
  f.d.step();
  f.click("Bass");
  f.click("FX", mod::kShift);  // (folded as well)
  CHECK(f.selected() == "Bass, Keys, FX");
  REQUIRE(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pads, Strings, FX, Riser, Bass 2, Keys 2, Piano 2, Pads 2, Strings 2, FX 2, Riser 2");
}

TEST_CASE("track selection (BR25.B): Shift+click after the track clicked before was folded away, in a group within a group: the range ends there") {
  TracksFixture f;
  f.click("Strings");  // in Pads, in Keys
  f.arr->toggleFold(f.id("Keys"));
  f.d.step();
  f.click("FX", mod::kShift);
  CHECK(f.selected() == "Strings, FX");  // (not on to the master)
  f.click("Drums", mod::kShift);
  CHECK(f.selected() == "Drums, Bass, Keys, Piano, Pads, Strings");
}

TEST_CASE("track selection (BR25.B): the returns and the master are in the range as they are listed") {
  TracksFixture f("mixer");
  f.click("Lead");
  f.click("B Delay", mod::kShift);
  CHECK(f.selected() == "Lead, A Reverb, B Delay");
  f.click("Master", mod::kShift);
  CHECK(f.selected() == "Lead, A Reverb, B Delay, Master");
  // Tracks and a return duplicated: each in its list, the master is left out.
  REQUIRE(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pad, Lead, Lead 2, A Reverb, B Delay, A Reverb 2, B Delay 2");
  CHECK(f.selected() == "Lead 2, A Reverb 2, B Delay 2");
}

TEST_CASE("track selection (BR25.B): the mixer's strips follow the same rule, show it, and Ctrl+D works from there") {
  TracksFixture f("mixer", 1400, 900);
  MixerView* m = findMixer(*f.shell);
  REQUIRE(m != nullptr);
  REQUIRE(f.d.press("Ctrl+Alt+M") == KeyResult::Action);
  REQUIRE(m->shown());
  f.d.tree().layoutNow();
  const auto click = [&](std::string_view name, Mods mods) {
    const IRect r = m->strip(f.id(name))->rect();
    f.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + 8)}, mods);
    f.d.step();
  };
  const auto marked = [&] {
    std::vector<std::string> v;
    for (const MixerStrip* s : m->strips())
      if (s->selected()) v.push_back(s->title());
    return TracksFixture::joined(v);
  };
  click("Bass", mod::kNone);
  CHECK(marked() == "Bass");
  click("Pad", mod::kShift);
  CHECK(f.selected() == "Bass, Keys, Piano, Pad");
  CHECK(marked() == f.selected());
  click("Keys", mod::kCtrl);
  CHECK(marked() == "Bass, Piano, Pad");
  click("Lead", mod::kNone);
  CHECK(marked() == "Lead");
  REQUIRE(f.d.press("Ctrl+D") == KeyResult::Action);
  f.d.step();
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pad, Lead, Lead 2, A Reverb, B Delay");
  CHECK(marked() == "Lead 2");
}

// ---- Ctrl+D and the others (2026-12-23_22-55-08) -------------------------------------------------------------------------

TEST_CASE("track selection (BR25.B): Ctrl+D held copies a track once; the next press copies again") {
  TracksFixture f;
  f.click("Bass");
  const std::string before = f.names();
  for (size_t press = 1; press <= 2; ++press) {
    f.d.keyDown('d', mod::kCtrl);
    const std::string once = f.names();
    CHECK(once != before);
    for (int i = 0; i < 4; ++i) CHECK(f.d.keyDown('d', mod::kCtrl, true) == KeyResult::Action);  // (it goes no further either)
    f.d.keyUp('d', mod::kCtrl);
    CHECK(f.names() == once);
    CHECK(f.history() == press);
  }
}

TEST_CASE("track selection (BR25.B): Ctrl+D after a click on a track duplicates it: right after it, selected, one undo step") {
  TracksFixture f;
  f.click("Bass");
  const size_t h = f.history();
  const doc::Track bass = f.track("Bass");
  REQUIRE(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.names() == "Drums, Bass, Bass 2, Keys, Piano, Pads, Strings, FX, Riser");
  CHECK(f.selected() == "Bass 2");
  CHECK(f.track("Bass 2").clips.size() == bass.clips.size());
  CHECK(f.track("Bass 2").colour == bass.colour);
  CHECK(f.track("Bass") == bass);
  REQUIRE(f.d.press("Ctrl+D") == KeyResult::Action);  // once more: a copy of the copy, after it
  CHECK(f.names() == "Drums, Bass, Bass 2, Bass 3, Keys, Piano, Pads, Strings, FX, Riser");
  REQUIRE(f.d.press("Ctrl+Z") == KeyResult::Action);
  REQUIRE(f.d.press("Ctrl+Z") == KeyResult::Action);
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pads, Strings, FX, Riser");
  CHECK(f.history() == h);

  // Several, with a group: together after the last one.
  f.click("Drums");
  f.click("Keys", mod::kCtrl);
  REQUIRE(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pads, Strings, Drums 2, Keys 2, Piano 2, Pads 2, Strings 2, FX, Riser");
  CHECK(f.selected() == "Drums 2, Keys 2");
  // The master alone: nothing to do.
  f.click("Master");
  const size_t h2 = f.history();
  (void)f.d.press("Ctrl+D");
  CHECK(f.history() == h2);
}

TEST_CASE("track selection (BR25.B): copy, cut, paste and Delete are about the tracks too; clips copied later win again") {
  TracksFixture f;
  f.click("Bass");
  REQUIRE(f.d.press("Ctrl+C") == KeyResult::Action);
  f.click("Keys");
  size_t h = f.history();
  REQUIRE(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pads, Strings, Bass 2, FX, Riser");
  CHECK(f.selected() == "Bass 2");
  REQUIRE(f.d.press("Ctrl+X") == KeyResult::Action);
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pads, Strings, FX, Riser");
  f.click("Drums");
  REQUIRE(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(f.names() == "Drums, Bass 2, Bass, Keys, Piano, Pads, Strings, FX, Riser");
  REQUIRE(f.d.press("Delete") == KeyResult::Action);
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pads, Strings, FX, Riser");

  // A clip selected: the clip is what is copied, and what is pasted next.
  f.d.click(f.lane("Drums", kBar / 2));
  REQUIRE(f.arr->selection().clips.size() == 1);
  REQUIRE(f.d.press("Ctrl+C") == KeyResult::Action);
  h = f.history();
  REQUIRE(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pads, Strings, FX, Riser");
}

TEST_CASE("track selection (BR25.B): a return cut and pasted has what the tracks send to it again; pasted once more it is a copy without") {
  TracksFixture f("mixer", 1400, 900);
  const auto sends = [&](std::string_view to) {
    std::vector<std::string> v;
    const doc::TrackId ret = f.id(to);
    doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& t, const doc::Track*) {
      for (const doc::Send& s : t.mixer.sends)
        if (s.target == ret) v.push_back(t.name + " " + std::to_string(s.levelDb) + (s.preFader ? " pre" : ""));
    });
    return TracksFixture::joined(v);
  };
  const std::string before = sends("A Reverb");
  REQUIRE_FALSE(before.empty());
  f.click("A Reverb");
  REQUIRE(f.d.press("Ctrl+X") == KeyResult::Action);
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pad, Lead, B Delay");
  const size_t h = f.history();
  REQUIRE(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(f.history() == h + 1);
  CHECK(f.names() == "Drums, Bass, Keys, Piano, Pad, Lead, B Delay, A Reverb");
  CHECK(sends("A Reverb") == before);
  REQUIRE(f.d.press("Ctrl+V") == KeyResult::Action);
  CHECK(sends("A Reverb 2").empty());
  CHECK(sends("A Reverb") == before);
}

TEST_CASE("track selection (BR25.B): the status line says which cable a copy does without") {
  TracksFixture f;
  const auto run = [&](const doc::ops::EditResult& e) {
    REQUIRE_MESSAGE(e.ok(), (e.ok() ? std::string() : e.error().message));
    REQUIRE(f.ctx.store().dispatch(e->command).ok());
    return e->tracks;
  };
  const doc::TrackId vox = run(doc::ops::createTrack(*f.ctx.doc(), f.ctx.store().ids(), doc::TrackKind::Audio, {}, "Vox")).at(0);
  doc::Wire from;
  from.mixerOut = f.id("Bass");
  run(doc::ops::setAudioFrom(*f.ctx.doc(), f.ctx.store().ids(), vox, doc::AudioFrom::output(from)));
  f.d.step();
  f.click("Bass");
  REQUIRE(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.selected() == "Bass 2");
  CHECK(f.ctx.status() == "Duplicate Track: without the cable onto Vox's Audio In (it takes one source)");
}

TEST_CASE("track selection (BR25.B): clips and a time range keep their Ctrl+D; a header click after a click in a lane means the track") {
  TracksFixture f;
  const std::string names = f.names();
  // A clip.
  f.d.click(f.lane("Bass", kBar / 2));
  REQUIRE(f.arr->selection().clips.size() == 1);
  REQUIRE(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.names() == names);
  REQUIRE(f.ctx.undo());
  // A range, also when more headers are clicked with Ctrl (GR.11: it then spans them).
  f.d.drag(f.lane("Bass", kBar + 100), f.lane("Bass", 2 * kBar + 100), 6);
  REQUIRE(f.arr->selection().range);
  f.click("Drums", mod::kCtrl);
  REQUIRE(f.arr->selection().range);
  REQUIRE(f.d.press("Ctrl+D") == KeyResult::Action);
  CHECK(f.names() == names);
  REQUIRE(f.ctx.undo());
  // The insert marker a click in an empty lane sets: gone with a header click, also with Ctrl or Shift (Delete did nothing then).
  f.d.click(f.lane("Strings", kBar));
  REQUIRE(f.arr->selection().time.has_value());
  f.click("Drums", mod::kCtrl);
  CHECK(f.selected() == "Drums, Strings");
  CHECK_FALSE(f.arr->selection().time.has_value());
  REQUIRE(f.d.press("Delete") == KeyResult::Action);
  CHECK(f.names() == "Bass, Keys, Piano, Pads, FX, Riser");
}

TEST_CASE("track selection (BR25.B): the menu of a right-clicked header has Cut, Copy, Paste, Duplicate and Delete, for that track or for all selected ones it is among") {
  TracksFixture f;
  const auto open = [&](std::string_view name) {
    f.d.click(f.title(name), mod::kNone, PointerButton::Right);
    f.d.step();
    Menu* m = f.shell->overlay().openCount() != 0 ? dynamic_cast<Menu*>(f.shell->overlay().top()) : nullptr;
    REQUIRE(m != nullptr);
    return m;
  };
  const auto item = [&](const Menu& m, std::string_view label) {
    const auto it = std::find_if(m.items().begin(), m.items().end(), [&](const MenuItem& i) { return i.label == label; });
    REQUIRE_MESSAGE(it != m.items().end(), std::string(label));
    return static_cast<int32_t>(it - m.items().begin());
  };
  const auto pick = [&](const Menu& m, std::string_view label) {
    const IRect r = m.itemRect(item(m, label));
    f.d.click({static_cast<float>(r.x + r.w / 2), static_cast<float>(r.y + r.h / 2)});
    f.d.step();
  };
  const std::string names = f.names();
  Menu* menu = open("Bass");
  CHECK(f.selected() == "Bass");
  for (const char* label : {"Cut", "Copy", "Duplicate", "Delete"}) CHECK(menu->selectable(item(*menu, label)));
  CHECK_FALSE(menu->selectable(item(*menu, "Paste")));  // nothing copied yet
  pick(*menu, "Duplicate");
  CHECK(f.names() == "Drums, Bass, Bass 2, Keys, Piano, Pads, Strings, FX, Riser");
  CHECK(f.selected() == "Bass 2");
  REQUIRE(f.ctx.undo());
  // One of the selected ones: all of them. Another one: that one alone.
  f.click("Drums");
  f.click("Bass", mod::kCtrl);
  menu = open("Drums");
  CHECK(f.selected() == "Drums, Bass");
  pick(*menu, "Delete");
  CHECK(f.names() == "Keys, Piano, Pads, Strings, FX, Riser");
  REQUIRE(f.ctx.undo());
  CHECK(f.names() == names);
  f.click("Drums");
  menu = open("Bass");
  CHECK(f.selected() == "Bass");
  pick(*menu, "Copy");
  menu = open("Drums");
  pick(*menu, "Paste");
  CHECK(f.names() == "Drums, Bass 2, Bass, Keys, Piano, Pads, Strings, FX, Riser");
}

// ---- how it looks --------------------------------------------------------------------------------------------------------

TEST_CASE("render (BR25.B): a selected track is framed in the focus colour and its lane tinted all along, on dark and pale themes; not one with a clip selected") {
  TracksFixture f;
  REQUIRE(f.d.enableGpu().ok());
  for (const char* id : {"slate", "cream-board", "mandala-tiles"}) {
    CAPTURE(id);
    auto theme = loadTheme(themePresetPath(id));
    REQUIRE(theme.ok());
    const Rgba focus = theme->accent.focus;
    REQUIRE(f.d.setTheme(std::make_shared<const Theme>(std::move(*theme))).ok());
    const auto far = [](const uint8_t* p, const uint8_t* q) { return std::abs(p[0] - q[0]) + std::abs(p[1] - q[1]) + std::abs(p[2] - q[2]); };
    const auto shot = [&] {
      auto img = f.d.render();
      REQUIRE(img.ok());
      return std::move(*img);
    };
    f.click("Drums");
    f.d.leave();
    const Image before = shot();
    f.click("Strings");
    f.d.leave();
    const Image after = shot();
    const IRect h = f.header("Strings").rect();
    // The frame: its corners and the middle of its right side.
    for (const auto& [x, y] : {std::pair{h.x, h.y}, std::pair{h.x + h.w - 1, h.y + h.h / 2}, std::pair{h.x + h.w / 2, h.y + h.h - 2}}) {
      const uint8_t* p = after.pixel(static_cast<uint32_t>(x), static_cast<uint32_t>(y));
      CHECK(std::abs(static_cast<int>(p[0]) - static_cast<int>(redOf(focus))) <= 6);
      CHECK(std::abs(static_cast<int>(p[1]) - static_cast<int>(greenOf(focus))) <= 6);
      CHECK(std::abs(static_cast<int>(p[2]) - static_cast<int>(blueOf(focus))) <= 6);
    }
    // The lane, in a bar of either shade.
    for (const Ticks at : {kBar / 3, kBar + kBar / 3}) {
      const Vec2 p = f.lane("Strings", at);
      CHECK(far(before.pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(p.y)), after.pixel(static_cast<uint32_t>(p.x), static_cast<uint32_t>(p.y))) >= 12);
    }
    // A clip selected on it: no frame.
    f.d.click(f.lane("Piano", kBar / 2));
    REQUIRE(f.arr->selection().clips.size() == 1);
    f.d.leave();
    const IRect q = f.header("Piano").rect();
    const Image clip = shot();
    const uint8_t* p = clip.pixel(static_cast<uint32_t>(q.x + q.w - 1), static_cast<uint32_t>(q.y + q.h / 2));
    CHECK(std::abs(static_cast<int>(p[0]) - static_cast<int>(redOf(focus))) + std::abs(static_cast<int>(p[1]) - static_cast<int>(greenOf(focus))) > 20);
  }
}
