// bug-roll-playhead: the transport's playhead in the clip view (clip time) and the ruler as its scrub area; Follow.
// The polling is the arrangement's (ArrangementView::schedulePlayhead): read the port only while playing and shown,
// wake in the frame that shows the line on its next device pixel, damage only its old and new columns.

#include "roll_playhead.h"

#include <algorithm>
#include <cmath>

#include "../common/playhead_pace.h"
#include "pq/document/clip_time.h"
#include "pq/ui/theme.h"
#include "pq/views/piano_roll/clip_view.h"
#include "roll_widgets.h"

namespace pq::views::roll {

using namespace pq::ui;

std::optional<Ticks> contentAtSong(const doc::NoteClip& c, Ticks song) noexcept {
  if (song < c.start || song >= c.start + c.length) return std::nullopt;
  return doc::clipContentAt(c, song - c.start);
}

Ticks songAtContent(const doc::NoteClip& c, Ticks content, std::optional<Ticks> playing) noexcept {
  const Ticks length = std::max<Ticks>(1, c.length);
  if (!doc::clipLooped(c)) return c.start + std::clamp<Ticks>(content - c.contentStart, 0, length - 1);
  const Ticks c0 = doc::clipContentAt(c, 0);  // the start marker, folded into the loop
  const Ticks ls = c.loop.start, le = c.loop.end, loopLen = le - ls;
  const Ticks first = le - c0;  // the first pass: content [c0, loop end)
  content = std::clamp<Ticks>(content, std::min(c0, ls), le - 1);
  const bool inFirst = content >= c0, inLoop = content >= ls;
  if (playing && *playing >= c.start && *playing < c.start + length) {
    const Ticks o = *playing - c.start;
    if (o < first) {
      if (inFirst) return c.start + (content - c0);
    } else if (inLoop) {
      return c.start + first + (o - first) / loopLen * loopLen + (content - ls);
    }
  }
  if (inFirst) return c.start + (content - c0);
  return c.start + first + (content - ls);  // before the start marker, inside the loop: the first repeat
}

void paintPlayhead(PaintContext& ctx, const RollState& s, const IRect& r) {
  if (!s.playhead || !ctx.res.theme) return;
  const float x = std::floor(s.xOfPlayed(static_cast<double>(*s.playhead)));  // GR.7: a played tick
  const float w = static_cast<float>(std::max(1, ctx.scale.px(1.0f)));
  if (x + w <= static_cast<float>(r.x) || x >= static_cast<float>(r.right())) return;
  ctx.dl.addRectFilled({x, static_cast<float>(r.y), x + w, static_cast<float>(r.bottom())}, ctx.res.theme->arrangement.playhead);
}

Ticks scrubAt(RollState& s, double contentTick, Mods mods, Ticks last) {
  const doc::NoteClip* c = s.clip();
  if (!c) return last;
  Ticks t = static_cast<Ticks>(std::floor(contentTick));
  const Grid g = s.grid();
  if (!mod::snapFree(mods) && g.snapping()) t = g.snap(t);  // SW.7: Shift exactly where clicked
  t = static_cast<Ticks>(std::llround(s.displayFwd(static_cast<double>(t))));  // GR.7: from where that written tick plays
  const PlayheadSnapshot ph = s.ctx.transport().playhead();
  const Ticks song = std::max<Ticks>(0, songAtContent(*c, t, ph.playing ? std::optional<Ticks>(ph.tick) : std::nullopt));
  if (song == last) return last;
  s.ctx.playFrom(song);
  return song;
}

}  // namespace pq::views::roll

namespace pq::views {

using namespace pq::ui;
using roll::RollState;

std::optional<Ticks> ClipView::playheadTick() const noexcept { return state_->playhead; }

bool ClipView::shownNow() const noexcept {
  if (!tree()) return false;
  for (const Widget* w = this; w != nullptr; w = w->parent())
    if (!w->visible()) return false;
  return true;
}

// On transport notifications (play / stop, a jump, the start marker, Follow), a new clip, the detail view shown or
// hidden, a document change while one is drawn: the only reads while stopped; none while hidden.
void ClipView::refreshPlayhead() {
  RollState& s = *state_;
  PlayheadSnapshot ph{};
  const bool on = shownNow() && s.hasClip();
  if (on) {
    ++playheadReads_;
    ph = ctx_.transport().shownPlayhead();
  }
  if (!on || !ph.playing) {
    // bug-paused-playhead (user 2026-11-15): stopped, the line stays where playback stopped / was placed (where
    // Shift+Space resumes), so the roll shows where the song is; read once per notification, no timer.
    showPlayhead(on ? roll::contentAtSong(*s.clip(), ph.tick) : std::nullopt);
    if (playheadTimer_) {
      cancelTimer(playheadTimer_);
      playheadTimer_ = 0;
    }
    return;
  }
  showPlayhead(roll::contentAtSong(*s.clip(), ph.tick));
  if (!playheadTimer_) schedulePlayhead(ph.tick, ph.jumpsIn);
}

void ClipView::onTimer(uint32_t id) {
  if (id != playheadTimer_) return;
  playheadTimer_ = 0;
  readPlayhead();
}

void ClipView::readPlayhead() {
  RollState& s = *state_;
  if (!shownNow() || !s.hasClip()) {
    refreshPlayhead();
    return;
  }
  ++playheadReads_;
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  if (!ph.playing) {
    refreshPlayhead();
    return;
  }
  const std::optional<Ticks> c = roll::contentAtSong(*s.clip(), ph.tick);
  const IRect a = s.area();
  auto inView = [&](Ticks t) {
    const float x = s.xOfPlayed(static_cast<double>(t));
    return x >= static_cast<float>(a.x) && x < static_cast<float>(a.right() - 1);
  };
  // Follow (the arrangement's switch): the roll pages, the playhead to its left edge, when the playhead leaves the
  // view or enters the clip outside it — not while a gesture runs, nor when the user scrolled away from it (the last
  // position drawn is out of view then too).
  const bool wasIn = !s.playhead || inView(*s.playhead);
  if (c && a.w > 0 && ctx_.follow() && wasIn && s.drag.kind == roll::DragKind::None && !inView(*c)) {
    s.playhead = c;  // the scroll repaints everything: no column damage
    s.scrollToTick(static_cast<double>(*c));
  } else {
    showPlayhead(c);
  }
  schedulePlayhead(ph.tick, ph.jumpsIn);
}

// While playing, wake in the frame that shows the line on its next device px (from the tempo there), at the latest after
// 100 ms, and when it jumps: at the clip's start and end, and where the clip's loop goes round.
void ClipView::schedulePlayhead(Ticks song, double jumpsIn) {
  const RollState& s = *state_;
  const double bpm = ctx_.doc()->timeline->tempoMap.bpmAt(song);
  const double ticksPerSecond = std::max(1e-9, bpm / 60.0 * static_cast<double>(kPpq));
  double x = 0.0, pxPerSecond = 0.0;  // (outside the clip there is no line)
  if (const doc::NoteClip* c = s.clip(); c && song < c->start + c->length) {
    Ticks jump = song < c->start ? c->start : c->start + c->length;
    if (const std::optional<Ticks> at = roll::contentAtSong(*c, song)) {
      x = static_cast<double>(s.xOfPlayed(static_cast<double>(*at)));
      pxPerSecond = s.pxPerTick() * ticksPerSecond;
      if (doc::clipLooped(*c) && *at < c->loop.end) jump = std::min(jump, song + (c->loop.end - *at));
    }
    jumpsIn = std::min(jumpsIn, static_cast<double>(jump - song) / ticksPerSecond);
  }
  playheadTimer_ = requestFrameTimer(playheadWait(x, pxPerSecond, jumpsIn));
}

void ClipView::showPlayhead(std::optional<Ticks> content) {
  RollState& s = *state_;
  if (content == s.playhead) return;
  const std::optional<Ticks> old = s.playhead;
  s.playhead = content;
  if (old && content && std::floor(s.xOfPlayed(static_cast<double>(*old))) == std::floor(s.xOfPlayed(static_cast<double>(*content)))) return;
  if (old) damagePlayhead(*old);
  if (content) damagePlayhead(*content);
}

// The line's pixels (plus one either side) from the ruler's top down through the velocity lane, over the note area's
// columns.
void ClipView::damagePlayhead(Ticks content) {
  UiTree* tr = tree();
  const RollState& s = *state_;
  if (!tr || !s.rulerView) return;
  const IRect a = s.area();
  const float x = std::floor(s.xOfPlayed(static_cast<double>(content)));
  const int32_t w = std::max(1, tr->uiScale().px(1.0f));
  if (a.w <= 0 || x + static_cast<float>(w) < static_cast<float>(a.x) || x >= static_cast<float>(a.right())) return;
  const int32_t top = s.rulerView->rect().y;
  const int32_t bottom = s.laneView && s.laneView->visible()       ? s.laneView->rect().bottom()
                         : s.grooveView && s.grooveView->visible() ? s.grooveView->rect().bottom()
                                                                   : a.bottom();
  const IRect col = intersect({static_cast<int32_t>(x) - 1, top, w + 2, bottom - top}, {a.x, top, a.w, bottom - top});
  if (!col.empty()) tr->damage().add(col.toRect());
}

}  // namespace pq::views
