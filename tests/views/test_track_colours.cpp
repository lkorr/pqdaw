// BR25.B: the colours new tracks and groups get, by the keys the user presses; and that ops::kTrackColours are the vivid colours of
// every theme's palette (the document knows no themes).

#include <set>

#include "pq/document/edit_tracks.h"
#include "pq/ui/theme.h"
#include "tracks_fixture.h"

using namespace pq;
using namespace pq::ui;
using namespace pq::views;
using vtest::TracksFixture;

TEST_CASE("track colours (BR25.B): the colours new tracks get are the palette's vivid row without its grey, in every theme") {
  REQUIRE(doc::ops::kTrackColours.size() == kClipPaletteColumns - 1);
  for (const ThemePreset& preset : themePresets()) {
    CAPTURE(std::string(preset.id));
    const auto theme = loadTheme(themePresetPath(preset.id));
    REQUIRE_MESSAGE(theme.ok(), (theme.ok() ? std::string() : theme.error().message));
    REQUIRE(theme->clipPalette.size() == kClipPaletteSize);
    for (size_t i = 0; i < doc::ops::kTrackColours.size(); ++i) {
      const Rgba c = theme->clipPalette[i];
      CHECK(((redOf(c) << 16) | (greenOf(c) << 8) | blueOf(c)) == doc::ops::kTrackColours[i]);
    }
  }
}

TEST_CASE("track colours (BR25.B, real dispatch): Ctrl+T, Ctrl+Shift+T, Ctrl+Alt+T and Ctrl+G give a colour no other track has") {
  TracksFixture f;
  // (10 tracks are there, some of a colour that is not in the row: a few new ones still find one of their own.)
  const auto alone = [&](doc::TrackId t) {
    const doc::Colour c = doc::findTrackPtr(*f.ctx.doc(), t)->colour;
    bool other = false;
    doc::forEachTrack(*f.ctx.doc(), [&](const doc::Track& x, const doc::Track*) { other = other || (x.id != t && x.kind != doc::TrackKind::Master && x.colour == c); });
    return !other && !(c == doc::Colour{});
  };
  f.click("Bass");
  for (const char* chord : {"Ctrl+T", "Ctrl+Shift+T", "Ctrl+Alt+T"}) {
    CAPTURE(chord);
    REQUIRE(f.d.press(chord) == KeyResult::Action);
    REQUIRE(f.arr->selection().tracks.size() == 1);
    CHECK(alone(f.arr->selection().tracks[0]));
  }
  f.click("Drums");
  f.click("Bass", mod::kCtrl);
  REQUIRE(f.d.press("Ctrl+G") == KeyResult::Action);
  REQUIRE(f.arr->selection().tracks.size() == 1);
  const doc::TrackId g = f.arr->selection().tracks[0];
  REQUIRE(doc::findTrackPtr(*f.ctx.doc(), g)->kind == doc::TrackKind::Group);
  CHECK(alone(g));
}
