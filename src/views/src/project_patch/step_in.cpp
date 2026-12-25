// NV.1: a click goes in. Where the whole song is shown (Islands) a click on the island of a track or a group track the view is not on
// goes to it, one layer at a time: from the song to the group, from the group to the track in it, from a track to its neighbour. A
// double click goes all the way to the track that was clicked (on its name: names it anew, as before). Q goes one layer out
// (ProjectCanvas::onKey), so the two undo each other.
//
// WHAT IS A CLICK ON AN ISLAND. Its name, its ground and its track's node, at every zoom. Under kWorkZoom also whatever stands on it:
// nothing there can be aimed at, so a knob is not turned by a click that was meant for the track. In the track the view is on, and
// close up, a click is what it always was. A press that moves is a drag, as before; Shift, Ctrl and Alt are the selection's and the pan's.
//
// The release does it, after the press was taken back (onInteractionCancelled): what the press would have begun (a selection box, a
// cable, a lift) has not begun. The island a click would go to is lit under the pointer. UI thread only.

#include <algorithm>
#include <cmath>
#include <string>
#include <utility>
#include <vector>

#include "../common/drag.h"
#include "internal.h"
#include "pq/views/project_patch/project_patch_view.h"

namespace pq::views::project_patch {

using Level = ProjectPatchView::Level;

ProjectCanvas::StepIn ProjectCanvas::stepAt(ui::Vec2 pos) const {
  const ProjectPatchView& v = view_;
  if (!scene() || !v.wholeSong() || v.embedded() || !rect().contains(pos)) return {};
  const ProjectPatch& pp = v.patch();
  if (pp.rooted || pp.islands.empty()) return {};
  StepIn s;
  s.all = view().zoom < kWorkZoom;
  const uint32_t node = nodeAt(pos), named = node == kNone ? trackNameAt(toWorld(pos)) : kNone;
  const uint32_t band = node != kNone ? pp.nodes[node].band : named != kNone ? named : bandAt(pos);
  if (band >= pp.bands.size()) return {};
  if (!s.all && named == kNone) {
    const Node* n = node != kNone ? &pp.nodes[node] : nullptr;
    const bool ground = n == nullptr || n->kind == NodeKind::Track || (n->group && n->groupOpen && interiorAt(node, pos));
    if (!ground || pinAt(pos).valid() || edgeAt(pos) != kNone) return {};
  }
  const std::span<const Level> here = v.levels();
  for (const Level& l : v.pathTo(ProjectPatchView::levelOf(pp.bands[band].track))) {
    if (l.kind != Level::Kind::Track || std::find(here.begin(), here.end(), l) != here.end()) continue;
    if (!s.to.valid()) s.to = doc::TrackId{l.id};
    s.at = doc::TrackId{l.id};
  }
  s.name = named != kNone;
  return s;
}

bool ProjectCanvas::stepPointer(const ui::PointerEvent& e) {
  using T = ui::PointerType;
  const bool left = e.button == ui::PointerButton::Left;
  if (e.type == T::Down) {
    const bool plain = left && (e.mods & ui::mod::kChordMask) == ui::mod::kNone && drag_ == Drag::None && !sticky_ && !view_.context().midiMapMode();
    if (const StepIn s = std::exchange(stepped_, {}); plain && e.clickCount >= 2 && s) {  // the second of a double click: where the first was
      swallowUp_ = true;
      if (s.name) (void)view_.renameTrack(s.at);
      else (void)view_.goToLevel(ProjectPatchView::levelOf(s.at));
      return true;
    }
    step_ = plain && !resizeHeld() && !backWireHeld() ? stepAt(e.pos) : StepIn{};
    stepPress_ = e.pos;
    return false;
  }
  if (e.type == T::Move) {
    const float slop = drag::kClickSlop * (tree() ? tree()->scale() : 1.0f);
    if (step_ && std::max(std::fabs(e.pos.x - stepPress_.x), std::fabs(e.pos.y - stepPress_.y)) >= slop) step_ = {};  // a drag
    if (drag_ == Drag::None && !step_) hoverStep((e.mods & ui::mod::kChordMask) == ui::mod::kNone && !bandDrawn() ? stepAt(e.pos) : StepIn{});
    else if (drag_ != Drag::None && !step_) hoverStep({});
    return false;
  }
  if (e.type == T::Leave) hoverStep({});
  if (e.type != T::Up || !left || !step_) return false;
  const StepIn s = std::exchange(step_, {});
  if (swallowUp_) return false;  // (something else took the press)
  onInteractionCancelled();
  hoverStep({});
  clearSelection();
  view_.selectGroup({});
  view_.clickTrack(s.to, ui::mod::kNone);
  laneFocus_ = false;  // (gone to, not edited: the next Delete is not the track's)
  stepped_ = s;
  (void)view_.goToLevel(ProjectPatchView::levelOf(s.to));
  return true;
}

void ProjectCanvas::hoverStep(const StepIn& s) {
  if (s.to == hoverStep_.to && s.at == hoverStep_.at) return;
  const auto damage = [&](doc::TrackId t) {
    ui::Rect r;
    if (!t.valid() || tree() == nullptr || !view_.levelRect(ProjectPatchView::levelOf(t), r)) return;
    ui::Rect d = deviceRect(r.x0, r.y0, r.x1 - r.x0, r.y1 - r.y0);
    d = {d.x0 - 4.0f, d.y0 - 4.0f, d.x1 + 4.0f, d.y1 + 4.0f};
    if (const ui::IRect in = ui::intersect(toIRect(d), rect()); !in.empty()) tree()->damagePart(*this, in);
  };
  if (s.to != hoverStep_.to) damage(hoverStep_.to), damage(s.to);
  hoverStep_ = s;
  infoChanged();
}

uint32_t ProjectCanvas::stepRegion() const noexcept {
  return hoverStep_.to.valid() ? view_.patch().bandOf(hoverStep_.to) : kNone;
}

ui::InfoText ProjectCanvas::stepInfo() const {
  if (drag_ != Drag::None || !hoverStep_) return {};
  const doc::Track* to = doc::findTrackPtr(*view_.context().doc(), hoverStep_.to);
  const doc::Track* at = doc::findTrackPtr(*view_.context().doc(), hoverStep_.at);
  if (to == nullptr || at == nullptr) return {};
  std::string body = "Click: the view goes to it.";
  if (hoverStep_.name) body += " Double click: a new name for " + at->name + ".";
  else if (at != to) body += " Double click: straight to " + at->name + ".";
  return {"Go to " + to->name, body + " Q: one layer out again. A drag moves what is pressed."};
}

}  // namespace pq::views::project_patch
