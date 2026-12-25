// See track_face.h.

#include "track_face.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numbers>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "../arrangement/internal.h"
#include "../mixer/internal.h"
#include "clip_miniature.h"
#include "internal.h"
#include "pq/core/grid.h"
#include "pq/document/edit_tracks.h"
#include "pq/ui/face_painter.h"
#include "pq/ui/theme.h"
#include "pq/ui/widget.h"
#include "pq/views/arrangement/arrangement.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/transport_port.h"
#include "pq/views/view_context.h"

namespace pq::views::project_patch {

using ui::Rect;
using ui::Rgba;
using ui::Vec2;

namespace {

constexpr float kPi = std::numbers::pi_v<float>;
constexpr float W = kTrackNodeW, H = kTrackNodeH;

// Geometry (face-local world units).
constexpr float kR = 7.0f;       // the body's corners
constexpr float kHeadH = 22.0f;
constexpr float kNameX = 9.0f, kNameX1 = 164.0f;
constexpr Rect kPills[3] = {{170.0f, 4.0f, 186.0f, 18.0f}, {189.0f, 4.0f, 205.0f, 18.0f}, {208.0f, 4.0f, 224.0f, 18.0f}};
constexpr Rect kMini{8.0f, 29.0f, 224.0f, 80.0f};
constexpr float kLineY = 94.0f;
constexpr Rect kPosition{8.0f, 86.0f, 78.0f, 102.0f};  // where the playhead's position stands (repainted alone)
constexpr float kNamePx = 10.5f, kPillPx = 8.5f, kLinePx = 9.5f;

constexpr std::array<TrackPin, 4> kNotePins{{{"notes", "notes", 53.0f, true},
                                             {doc::kNoteOutputs[0].port, doc::kNoteOutputs[0].pin, 68.0f, false},
                                             {doc::kNoteOutputs[1].port, doc::kNoteOutputs[1].pin, 83.0f, false},
                                             {doc::kNoteOutputs[2].port, doc::kNoteOutputs[2].pin, 98.0f, false}}};
constexpr std::array<TrackPin, 1> kAudioPins{{{"out", "out", 53.0f, true}}};

bool in(const Rect& r, Vec2 p) noexcept { return p.x >= r.x0 && p.x <= r.x1 && p.y >= r.y0 && p.y <= r.y1; }
Rect grow(Rect r, float d) noexcept { return {r.x0 - d, r.y0 - d, r.x1 + d, r.y1 + d}; }
Vec2 middle(const Rect& r) noexcept { return {(r.x0 + r.x1) * 0.5f, (r.y0 + r.y1) * 0.5f}; }

void outline(ui::FacePainter& p, const Rect& r, float rad, float t, Rgba col) {
  if (ui::alphaOf(col) == 0) return;
  p.line({r.x0 + rad, r.y0}, {r.x1 - rad, r.y0}, t, col);
  p.line({r.x0 + rad, r.y1}, {r.x1 - rad, r.y1}, t, col);
  p.line({r.x0, r.y0 + rad}, {r.x0, r.y1 - rad}, t, col);
  p.line({r.x1, r.y0 + rad}, {r.x1, r.y1 - rad}, t, col);
  p.arc({r.x0 + rad, r.y0 + rad}, rad, kPi, 1.5f * kPi, t, col);
  p.arc({r.x1 - rad, r.y0 + rad}, rad, -0.5f * kPi, 0.0f, t, col);
  p.arc({r.x1 - rad, r.y1 - rad}, rad, 0.0f, 0.5f * kPi, t, col);
  p.arc({r.x0 + rad, r.y1 - rad}, rad, 0.5f * kPi, kPi, t, col);
}

// `s`, cut to `width` units with an ellipsis.
void fit(const ui::FacePainter& p, const std::string& s, float px, float width, std::string& out) {
  static std::vector<ui::FacePainter::TextStop> stops;  // UI thread only
  out = s;
  if (p.textStops(s, px, stops) <= width) return;
  const float room = width - p.textWidth("…", px);
  uint32_t cut = 0;
  for (const auto& stop : stops)
    if (stop.x <= room) cut = std::max(cut, stop.byte);
  while (cut > 0 && s[cut - 1] == ' ') --cut;
  out.resize(cut);
  if (cut > 0) out += "…";
}

class TrackFace final : public Face {
public:
  TrackFace(ViewContext& ctx, doc::TrackId track, TrackFaceHooks hooks) : ctx_(ctx), id_(track), hooks_(std::move(hooks)) {
    // Play, stop, the insert marker while nothing plays: one look (frameTick); while it plays the host's readout clock asks.
    transport_ = ctx_.observe([this](uint32_t bits) {
      if ((bits & view_change::kTransport) != 0 && shown_ && host_ != nullptr) host_->wakePoll();
    });
  }

  // ---- geometry ----
  Vec2 worldSize() const noexcept override { return {W, H}; }
  FaceShape shape() const noexcept override { return {false, {0.0f, 0.0f}, kR}; }
  float outputY(size_t j, size_t n) const noexcept override {
    const std::span<const TrackPin> pins = trackPins(track_ != nullptr ? track_->kind : doc::TrackKind::Midi);
    return j < pins.size() ? pins[j].y : Face::outputY(j, n);
  }

  // ---- static layers: the body; the header and the rim in the track's colour ----
  uint32_t staticLayerCount() const noexcept override { return 2; }
  uint64_t staticKey(uint32_t) const override { return 0x545241434B4E4F44ull; }  // every track node is the same size
  Rgba staticLayerColour(const ui::Theme& th, uint32_t layer) const noexcept override { return layer == 0 ? th.face.body : headColour(th); }
  void paintStatic(ui::FacePainter& p, uint32_t layer) const override {
    const Rgba w = ui::rgba(255, 255, 255);
    if (layer == 0) return p.roundedRect({0.0f, 0.0f, W, H}, kR, w);
    p.roundedRect({0.0f, 0.0f, W, 2.0f * kR}, kR, w);
    p.roundedRect({0.0f, kR, W, kHeadH}, 0.0f, w);
    outline(p, {0.5f, 0.5f, W - 0.5f, H - 0.5f}, kR - 0.5f, 1.0f, w);
  }

  // ---- painting ----
  void paintLive(ui::FacePainter& p, const FaceEnv& env) override {
    if (env.ghost) return;
    const ui::Theme& th = *env.theme;
    uiScale_ = env.uiScale;
    if (sync()) pick();
    if (track_ == nullptr) return;
    small_ = small(p.transform().scale);
    if (!looked_ || small_) look();  // (small: nothing follows the playhead, so what is drawn is of now)

    if (p.meetsClip({0.0f, 0.0f, W, kHeadH})) paintHeader(p, th);
    if (p.meetsClip(kMini)) paintMiniature(p, th);
    if (p.meetsClip({0.0f, kPosition.y0, W, kPosition.y1})) {
      if (hasPosition() && !small_) p.textAligned({kMini.x0 + 1.0f, kLineY}, position_.view(), kLinePx, th.face.textDim, 0.0f);
      p.textAligned({W * 0.5f, kLineY}, range_.view(), kLinePx, th.face.textDim, 0.5f);
      p.textAligned({kMini.x1 - 1.0f, kLineY}, track_->kind == doc::TrackKind::Audio ? "audio" : "notes", kLinePx, th.face.text, 1.0f);
    }
    if (!track_->active) p.roundedRect({0.0f, 0.0f, W, H}, kR, ui::mulAlpha(th.face.body, 0.5f));
    if (env.selected || (env.hovered && (hovered_ == kFrame || hovered_ == kTrackClip)))
      outline(p, {0.6f, 0.6f, W - 0.6f, H - 0.6f}, kR - 0.6f, env.selected ? 1.75f : 1.25f, env.selected ? th.circuit.selected : th.circuit.hover);
  }
  void liveRects(std::vector<Rect>& out) const override { out.push_back({0.0f, 0.0f, W, H}); }

  // ---- the playhead ----
  void attach(FaceHost* host) override { host_ = host; }
  void setShown(bool shown) override {
    shown_ = shown;
    if (shown) return;
    snapshot_.reset();  // a node off the screen keeps no old project
    track_ = nullptr, tuning_ = nullptr;
    looked_ = false;
    moved_.clear();
  }
  bool frameTick() override {
    if (!shown_) return false;
    const bool changed = sync();
    if (track_ == nullptr) return false;
    if (small_) {
      looked_ = false;
      return false;
    }
    const std::optional<float> was = column();
    const bool wasPlaying = playing_;  // (the line has another colour then)
    const Text wasAt = hasPosition() ? position_ : Text{};
    const ShownClip shown = pick_;
    if (changed) pick();
    look();
    if (std::exchange(other_, false) || shown.index != pick_.index || shown.start != pick_.start || shown.end != pick_.end) {  // another clip
      whole_ = true;
      return true;
    }
    const std::optional<float> now = column();
    const size_t before = moved_.size();
    if (was != now || wasPlaying != playing_) {
      if (was) moved_.push_back(columnRect(*was));
      if (now) moved_.push_back(columnRect(*now));
    }
    if (wasAt != (hasPosition() ? position_ : Text{})) moved_.push_back(kPosition);
    return moved_.size() > before;
  }
  bool ticking() const noexcept override { return playing_ && shown_ && !small_; }
  bool movedRects(std::vector<Rect>& out) override {
    if (std::exchange(whole_, false)) {
      moved_.clear();
      return false;  // all of it (liveRects)
    }
    out.insert(out.end(), moved_.begin(), moved_.end());
    moved_.clear();
    return true;
  }

  // ---- interaction ----
  int32_t hitTest(Vec2 l, float pxPerUnit) const noexcept override {
    if (l.x < 0.0f || l.y < 0.0f || l.x > W || l.y > H) return kNone;
    if (small(pxPerUnit)) return kFrame;  // (no buttons one could not aim at)
    for (int32_t i = 0; i < 3; ++i)
      if (in(grow(kPills[i], 1.5f), l)) return i;
    return in(kMini, l) ? kTrackClip : kFrame;
  }
  bool onPointer(const FacePointer& e) override {
    if (e.kind != FacePointer::Kind::Down || e.button != ui::PointerButton::Left) return false;
    const doc::Track* t = ctx_.doc() ? doc::findTrackPtr(*ctx_.doc(), id_) : nullptr;
    const int32_t part = hitTest(e.local, e.pxPerUnit);
    if (t == nullptr || part < 0) return false;
    const doc::TrackId id = id_;  // (an edit may retire this face: nothing of it is read after one)
    if (part == kTrackClip) {
      if (e.clicks < 2 || !hooks_.openClip) return false;  // one press is the block's: select, move
      const ShownClip s = shownClip(model(), *t, at_, playing_);
      if (s.index == ShownClip::kNone) return false;
      const doc::ClipRef ref{id, t->clips[s.index].id};
      const auto open = hooks_.openClip;
      open(ref);
      return true;
    }
    const std::shared_ptr<MixerController> ctl = ctx_.mixer();
    if (ctl == nullptr || (part == kTrackArm && t->frozen)) return false;
    const bool additive = (e.mods & ui::mod::kCtrl) != 0;
    ViewContext& ctx = ctx_;
    if (part == kTrackActivator) ctl->activatorClicked(id);
    else if (part == kTrackSolo) (void)ctl->apply(ctx.pressSolo({&id, 1}, additive), "Solo");
    else (void)ctl->apply(doc::ops::armTrack(*ctx.doc(), id, additive), "Arm");
    return true;
  }
  bool dragging() const noexcept override { return false; }
  void cancelDrag() override {}
  ui::Cursor cursor(int32_t part) const noexcept override {
    return part >= kTrackActivator && part <= kTrackArm ? ui::Cursor::Pointer : ui::Cursor::Inherit;
  }
  void describe(int32_t part, std::string& title, std::string& body) const override {
    const doc::Track* t = ctx_.doc() ? doc::findTrackPtr(*ctx_.doc(), id_) : nullptr;
    title = "Track";
    body.clear();
    if (t == nullptr) return;
    title += " · " + t->name;
    switch (part) {
      case kTrackActivator:
        body = std::string("Track Activator (") + (!t->active ? "deactivated" : t->mixer.mute ? "off" : "on") +
               "): turns the track on or off. With several tracks selected, all of them. Hotkey: 0.";
        break;
      case kTrackSolo: body = "Solo: solos this track and unsolos the others. Ctrl-click solos several tracks."; break;
      case kTrackArm:
        body = t->frozen ? "Arm Recording: a frozen track records nothing." : "Arm Recording: arms the track for recording. Ctrl-click arms several tracks.";
        break;
      case kTrackClip: {
        const ShownClip s = shownClip(model(), *t, at_, playing_);
        if (s.index == ShownClip::kNone) {
          body = "The track has no clips.";
          break;
        }
        Text range;
        rangeOf(s, range);
        const std::string& name = t->clips[s.index].name();
        title = name.empty() ? std::string("Clip") : name;
        body = std::string(range.view()) + (playing_ ? ": the clip that plays (between clips: the next one)." : ": the clip at the insert marker, else the track's first.") +
               (hooks_.openClip ? " Double-click opens it." : "");
        break;
      }
      default:
        body = "The track's clips come out at the right: drag from there to an instrument or an effect. Drag the node to place it. Near "
               "enough it shows the clip that plays.";
    }
  }

private:
  // A short text without an allocation.
  struct Text {
    std::array<char, 48> c{};
    uint32_t n = 0;
    std::string_view view() const noexcept { return {c.data(), n}; }
    bool operator==(const Text& o) const noexcept { return view() == o.view(); }
    template <class... A>
    void print(const char* f, A... a) noexcept {
      n = static_cast<uint32_t>(std::clamp(std::snprintf(c.data(), c.size(), f, a...), 0, static_cast<int>(c.size()) - 1));
    }
  };

  arrangement::Model* model() const {
    ArrangementView* a = hooks_.arrangement ? hooks_.arrangement() : nullptr;
    return a != nullptr ? &a->model() : nullptr;
  }
  float uiScale() const noexcept {
    const ui::Widget* w = host_ != nullptr ? host_->hostWidget() : nullptr;
    return w != nullptr && w->tree() != nullptr ? w->tree()->scale() : uiScale_;
  }
  bool small(float pxPerUnit) const noexcept { return W * pxPerUnit < kTrackSmallPx * uiScale(); }

  // Whether the track plays at all (its colour, its clips' colour).
  static bool on(const doc::Track& t) noexcept { return t.active && !t.mixer.mute; }
  Rgba headColour(const ui::Theme& th) const noexcept {
    const doc::Track* t = track_ != nullptr ? track_ : ctx_.doc() ? doc::findTrackPtr(*ctx_.doc(), id_) : nullptr;
    if (t == nullptr) return th.face.frame;
    return on(*t) ? ui::hex(t->colour.rgb) : arrangement::inactiveColour();
  }

  // The document's track of now, what is derived from it. True: another snapshot; other_ (until it is asked for): the track, its number
  // or the song's bars are others in it.
  bool sync() {
    const doc::Snapshot& s = ctx_.doc();
    if (s == snapshot_) return false;
    const doc::Track* t = s ? doc::findTrackPtr(*s, id_) : nullptr;
    const std::shared_ptr<MixerController> ctl = ctx_.mixer();
    const std::string_view number = ctl != nullptr && t != nullptr ? ctl->activatorLabel(s, id_) : std::string_view{};
    const std::optional<doc::TrackPath> path = t != nullptr ? doc::findTrack(*s, id_) : std::nullopt;
    const doc::TuningDef* tuning = path ? doc::effectiveTuning(*s, *path) : nullptr;
    const bool same = snapshot_ != nullptr && t == track_ && number == number_ && tuning == tuning_ && s->timeline == snapshot_->timeline;
    snapshot_ = s;
    track_ = t;
    tuning_ = tuning;
    if (same) return true;
    other_ = true;
    number_ = number;
    title_ = t != nullptr ? t->name : std::string();
    name_.px = 0;
    return true;
  }
  // The clip for the position of now, and what the line says of it.
  void pick() {
    pick_ = track_ != nullptr ? shownClip(model(), *track_, at_, playing_) : ShownClip{};
    rangeOf(pick_, range_);
  }
  void rangeOf(const ShownClip& s, Text& out) const {
    out = {};
    if (s.index == ShownClip::kNone) return out.print("%s", "no clips");
    const doc::Snapshot& d = ctx_.doc();
    const RulerPosition a = rulerPosition(d->timeline->sigMap, s.start), b = rulerPosition(d->timeline->sigMap, s.end);
    int64_t end = b.bar;  // the bar line at or after its end
    if (b.beat != 1 || b.sixteenth != 1 || b.remainder != 0) end = end == -1 ? 1 : end + 1;
    if (end <= a.bar + 1) out.print("bar %lld", static_cast<long long>(a.bar));
    else out.print("bar %lld – %lld", static_cast<long long>(a.bar), static_cast<long long>(end));
  }
  // Reads the transport: the position, and the clip when it is another one there.
  void look() {
    const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
    const Ticks at = ph.playing ? ph.tick : ctx_.startMarker();
    const bool again = !looked_ || ph.playing != playing_ || at < pick_.from || at >= pick_.to;
    looked_ = true;
    playing_ = ph.playing;
    at_ = at;
    if (again) pick();
    const RulerPosition r = rulerPosition(ctx_.doc()->timeline->sigMap, at);
    if (r.bar != where_.bar || r.beat != where_.beat || r.sixteenth != where_.sixteenth || position_.n == 0)
      position_.print("%lld.%d.%d", static_cast<long long>(r.bar), r.beat, r.sixteenth);
    where_ = r;
  }
  bool hasPosition() const noexcept { return pick_.under; }
  // The playhead's column in the miniature as it was last painted (device px); none: it is not in the clip shown.
  std::optional<float> column() const noexcept {
    if (!pick_.under || !(body_.x1 > body_.x0)) return std::nullopt;
    return lanePlayheadX(body_, static_cast<double>(at_), static_cast<double>(pick_.start), static_cast<double>(pick_.end - pick_.start));
  }
  float columnW() const noexcept { return std::max(1.0f, std::round(uiScale_)); }
  Rect columnRect(float x) const noexcept {
    const Vec2 a = at0_.unmap({x, 0.0f}), b = at0_.unmap({x + columnW(), 0.0f});
    return {a.x, kMini.y0, b.x, kMini.y1};
  }

  // A name as cut for one size of text and one width; made again when either is another one.
  struct Cut {
    std::string text;
    uint32_t px = 0;
    float width = 0.0f;
  };
  const std::string& cut(const ui::FacePainter& p, Cut& c, float px, float width) const {
    const uint32_t dpx = p.textPixels(px);
    if (c.px != dpx || c.width != width || dpx == 0) fit(p, title_, px, width, c.text), c.px = dpx, c.width = width;
    return c.text;
  }
  Rgba ink(const ui::Theme& th, Rgba fill) {
    if (fill != inkOn_ || th.clip.text != inkDark_ || th.clip.textLight != inkLight_)
      ink_ = ui::textOn(th, fill), inkOn_ = fill, inkDark_ = th.clip.text, inkLight_ = th.clip.textLight;
    return ink_;
  }

  void paintHeader(ui::FacePainter& p, const ui::Theme& th) {
    const doc::Track& t = *track_;
    p.textAligned({kNameX, kHeadH * 0.5f}, cut(p, name_, kNamePx, kNameX1 - kNameX), kNamePx, ink(th, headColour(th)), 0.0f);
    pill(p, th, kTrackActivator, on(t), th.mixer.activatorOn, false);
    const bool heard = ctx_.soloHeard(t);  // (VS.19, as the mixer's: a solo that is but listened to: an outline)
    pill(p, th, kTrackSolo, heard, th.mixer.soloOn, heard != t.mixer.solo);
    pill(p, th, kTrackArm, ctx_.armShown(t), th.mixer.armOn, false);
  }
  void pill(ui::FacePainter& p, const ui::Theme& th, int32_t part, bool lit, Rgba litFill, bool apart) const {
    const Rect& r = kPills[part];
    p.roundedRect(r, 3.0f, hovered_ == part ? ui::lerp(th.face.body, th.face.track, 0.7f) : th.face.body);
    if (lit && !apart) p.roundedRect(grow(r, -1.0f), 2.2f, litFill);
    if (lit && apart) outline(p, grow(r, -0.9f), 2.2f, 0.9f, litFill);
    const Rgba col = lit && !apart ? th.mixer.activatorText : lit ? litFill : part == kTrackArm && track_->frozen ? th.face.textOff : th.face.ink;
    if (part == kTrackArm) p.disc(middle(r), 3.2f, col);
    else if (part == kTrackSolo) p.text(middle(r), "S", kPillPx, col);
    else p.text(middle(r), number_.empty() ? std::string_view("M") : std::string_view(number_), number_.size() > 2 ? 0.8f * kPillPx : kPillPx, col);
  }

  void paintMiniature(ui::FacePainter& p, const ui::Theme& th) {
    at0_ = p.transform();
    const Vec2 a = at0_.map({kMini.x0, kMini.y0}), b = at0_.map({kMini.x1, kMini.y1});
    body_ = snapRect({a.x, a.y, b.x, b.y});
    ui::DrawList& dl = p.drawList();
    const ui::ClipRect k = dl.clip();
    const ui::IRect clip{k.x0, k.y0, k.x1 - k.x0, k.y1 - k.y0};
    dl.addRectFilled(body_, ui::mulAlpha(th.face.track, 0.5f));
    if (pick_.index == ShownClip::kNone) return;
    paintClips({.dl = dl, .th = th, .ctx = ctx_, .model = model(), .track = *track_, .tuning = tuning_, .body = body_, .clip = clip,
                .start = static_cast<double>(pick_.start), .span = static_cast<double>(pick_.end - pick_.start), .sounds = on(*track_),
                .scale = uiScale_, .look = ClipLook::Face});
    if (const std::optional<float> x = small_ ? std::nullopt : column())
      dl.addVLine(*x, body_.y0, body_.y1, playing_ ? th.arrangement.playhead : th.arrangement.startMarker, columnW());
  }

  ViewContext& ctx_;
  doc::TrackId id_;
  TrackFaceHooks hooks_;
  FaceHost* host_ = nullptr;
  bool shown_ = false;
  // Of one snapshot of the document (sync; none while the node is off the screen).
  doc::Snapshot snapshot_;
  const doc::Track* track_ = nullptr;
  const doc::TuningDef* tuning_ = nullptr;
  bool other_ = false;
  std::string number_, title_;
  Cut name_;
  Rgba ink_ = 0, inkOn_ = 0, inkDark_ = 0, inkLight_ = 0;
  // Of the transport as last looked at. Painting takes these as they are, so parts painted at different times agree.
  bool looked_ = false, playing_ = false;
  Ticks at_ = 0;
  RulerPosition where_{};
  ShownClip pick_{};
  Text position_, range_;
  // Of the last paint.
  bool small_ = false;
  float uiScale_ = 1.0f;
  ui::FaceTransform at0_{};
  Rect body_{};
  // Of the looks since the host last asked (movedRects).
  std::vector<Rect> moved_;
  bool whole_ = false;
  ViewContext::Subscription transport_;  // last: it ends first
};

}  // namespace

std::span<const TrackPin> trackPins(doc::TrackKind kind) noexcept {
  if (kind == doc::TrackKind::Audio) return kAudioPins;
  return kNotePins;
}

std::unique_ptr<Face> makeTrackFace(ViewContext& ctx, doc::TrackId track, TrackFaceHooks hooks) {
  return std::make_unique<TrackFace>(ctx, track, std::move(hooks));
}

}  // namespace pq::views::project_patch
