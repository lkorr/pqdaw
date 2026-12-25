#pragma once

// The audio Clip View (T5.6, SPEC §9.4; T6.8 warping; AC.look: drawn as a device panel): the detail view's clip panel
// when the clip shown (ViewContext::detailClip) is an audio clip; the piano roll (ClipView) covers the same slot for note
// clips. Live's audio clip view, simplified:
//
//   audio-box (left): the name strip, file, rate · bits · channels · s, then three cards (audio_clip/clip_controls.h)
//     Clip   Transpose (the big knob), Detune, Gain knobs; Reverse chip, Fade In / Fade Out fill boxes
//     Warp   the Warp toggle and the six modes as a chip grid; BPM box with :2 and ×2 chips; Loop chip
//     <mode> the warp mode's settings (Beats / Tones / Texture / Complex Pro; hidden for the others)
//   sample (right): the loop strip (start marker, loop brace), the time ruler (bar.beat of the content for warped clips,
//     seconds of the file for Off), the warp strip (warped: the markers, each segment's speed), the waveform (the
//     sample's values in one ink, per channel, times the clip's gain) on a dark field, the clip's region lit and the rest
//     dimmed; a warped clip on its CONTENT axis (beats of the clip, each segment between markers stretched as it plays)
//     with the beat grid, each segment tinted by its speed against the source (faster / slower: two hues, stronger the
//     further from 1x); faint lines at the sample's transients (SampleAnalysis); the fades as curves over the ends.
//
// Edits (each one undo step; drags and wheel runs are one store gesture, so the clip follows live and plays the change):
//   Transpose  knob, value = the resolved cents (±kMaxTransposeCents); the document keeps an exact doc::AudioTranspose.
//              Drag: steps of the clip's tuning (Steps); Shift-drag: fine, free cents (Cents). Up / Down (and the wheel,
//              one notch each): one step in the transpose's unit (BR.Q: a degree of the tuning in Steps, the default; 1 ¢
//              in Cents; the next small ratio in Ratio — clip_edits.h steppedTranspose). Shift+Up / Down
//              (Shift+wheel): ± an octave, 1200 c whatever the tuning (AC.fix, the user's call: it was the tuning's
//              period), the unit kept where it can be (Steps ± its degrees per equave when the equave is 2/1, Cents
//              ± 1200, a Ratio × or ÷ 2; else cents: Bohlen-Pierce steps become cents). Typed (a digit while
//              focused, or double-click): "7" = 7 steps, "386.3c" / "386.3 ¢" = cents, "+7st" = semitones, "5/4" = an
//              exact ratio; Enter commits, Esc cancels. Delete: 0. Readout: "+7 stp" (steps), "+7 st" / "+386.3 ¢"
//              (cents), "5/4 · 386.3 ¢" (a ratio and its true size).   ops::setAudioClipTranspose (all but Re-Pitch)
//   Detune     knob ±50 ¢                                  ops::setAudioClipDetune (every mode but Re-Pitch)
//   Gain       knob, −inf … +24 dB                         ops::setAudioClipGain
//   Reverse    lit chip                                    ops::setAudioClipsReverse
//   Fade In / Fade Out  fill boxes, ms at the clip's tempo; the fill is the fade's share of the clip
//              ops::setAudioClipFades
//   Warp       lit toggle (warped or not; on: ViewPrefs::defaultWarpMode), then chips Re-Pitch / Beats / Tones /
//              Texture / Complex / Complex Pro. From Off the clip is warped from the shape it has: the BPM is the one
//              at which it plays at the speed it played (it sounds the same)   ops::setWarpMode
//   BPM, :2 ×2 the source tempo (halved / doubled)         ops::setAudioClipWarp
//   Loop       lit chip                                    ops::setAudioClipLoop
//   mode card  Beats: Preserve chips (Trans, 1/4 … 1/32), Transient Loop chips (→ once, →→ repeat forward, ↔ back and forth),
//              Envelope knob (%); Tones: Grain knob; Texture: Grain, Flux (%) knobs; Complex Pro: Formants (%),
//              Envelope (bins) knobs                      ops::setAudioClipWarpParams
//   Knobs as ui::Knob: drag (Shift fine), wheel, Up / Down, Delete / double-click = default, a digit types a value.
//   start marker  drag in the loop strip (Off: the source frame at the clip start; warped: the content start,
//              snapped to 1/16 notes, Shift: free)          SetAudioClip
//   loop brace    warped: drag its ends or the whole brace (1/16 notes, Shift: free)   ops::setAudioClipLoop
//   warp markers  (warped clips) double-click the waveform or the strip: add one (at a transient within reach, else
//              where clicked); double-click a marker: remove it; drag a marker: move it in content time, its source
//              frame kept, so the audio around it stretches (1/16 notes, Shift: free); Ctrl-drag: slide the source
//              under it (its content tick kept); click selects, Delete removes the selected one; Esc cancels a drag.
//              ops::addWarpMarker / moveWarpMarker / slideWarpMarker / removeWarpMarker
//   ZW.4: a transient in the warp strip shows a pale marker under the pointer: dragging it makes the marker and moves it
//              (one step). Where nothing holds the audio on a side of the dragged marker, the end of what the clip plays is
//              marked too, so the audio between stretches and the rest stays; the same for a clip's only marker.
//   ZW.4: a click    in the played part picks that place in the song: the insert marker and where Play starts, as a click on
//              the clip's body in the arrangement (ViewContext::pickClipTime); a drag selects time. On a transient within
//              reach, else on the grid; Shift: exactly there. Ctrl+E cuts there, and Ctrl+J, L, D, C, X, V are the arrangement's.
// ZW.5: several clips of one track (every audio clip it has in the highlighted stretch) are shown side by side at their song
//              times: a click on one edits that one alone, its name again or All: all of them; a cut stays in the window.
//   ZW.7: they are a piece of their track, larger: the song's grid runs behind and through them, the playhead and the insert
//              marker over the gaps too, and their names, their ends and the gaps between them do what they do in the
//              arrangement, with its own editing code (src/audio_clip/group_lane.h): move, trim, Alt: copy, Shift / Ctrl-click:
//              several, a click in a gap: the insert marker, a drag there: time, right-click: the edit menu, Delete, Ctrl+D ...
//              The stretch on show stays while a drag runs and is what its clips span after it. What is selected is what
//              the controls edit (several of them: those).
//   BR25.D: Ctrl+Shift-drag on the waveform slides the audio under the clip, which stays where it is (Live, as in the
//              arrangement): by grid steps, Alt too: off the grid; live, one undo step    ops::slideClipContents
//   QZ.1: Ctrl+U  Quantize: the transients nearest to the grid's lines onto them (the highlighted part, or the whole clip; an Off
//              clip is warped first); Ctrl+Shift+U: Quantize Settings (audio_clip/clip_quantize.h). Both in the right-click menu.
//   middle drag   scrolls the view. The playhead is drawn, and the insert marker (paler) while it is elsewhere.
//   right-click   Warp From Here (at the marker or point: markers after it go, the source reads at the detected tempo
//              from there), Warp as N-Bar Loop (N the power of two nearest the detected tempo, else 120 BPM), Delete
//              Warp Marker.  ops::warpFromHere / warpAsLoop (an Off clip warps in the "Default warp mode" preference)
// ZW.1 / ZW.2: in the sample window (audio_clip/sample_window.h) the same panel shows the clips it is given (showClips)
// rather than the detail clip, laid out stacked: the waveform on top, the cards in one row under it.
//   One clip     the view opens fitted to the part it plays; with a highlight (a time selection over part of the clip) to
//                that part, the rest dimmed. Edits are the whole clip's, as docked.
//   Several      no waveform (as Live's clip view: only what they have in common): the cards edit all of them, one undo
//                step per change. A control shows the first clip's value and, where they differ, the range they span;
//                moving it shifts every clip by as much; at an end of its range, typed or reset, all get that value.
//                A chip some of them have is outlined; pressing it gives it to all. The mode's card shows when they
//                share the mode.
// SX.2: the Clip / Warp / mode cards' edits, specs and readouts are pq/views/audio_clip/clip_edits.h, shared with the
// radial clip menu (pq/views/audio_clip/clip_menu.h), which offers every one of these controls around the clip.
//
// UI thread only.

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "pq/core/grid.h"
#include "pq/document/edit_core.h"
#include "pq/document/model.h"
#include "pq/tuning/tuning.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/ui/waveform.h"
#include "pq/ui/widget.h"
#include "pq/views/shell/shell.h"
#include "pq/views/view_context.h"

namespace pq::views {

struct HitLines;  // (src/common/hit_lines.h)

namespace audio_clip {
class SampleDisplay;
class TransposeKnob;
class ClipKnob;
class Chip;
class FillBox;
class Section;
class CardFlow;
}
class GroupDisplay;

// "7" → 7 steps, "700c" / "700 ¢" → cents, "+7st" → 700 cents, "3/2" → ratio; nullopt for anything else.
std::optional<doc::AudioTranspose> parseTranspose(std::string_view text);
std::string formatTranspose(const doc::AudioTranspose& t);
// T6.8: the bars of "Warp as N-Bar Loop" for a region of `seconds`: the power of two (1 … 64) whose tempo is nearest
// (in octaves) to `bpm` (> 0: the detected tempo), else to 120 BPM.
// The bar count "Warp as N-Bar Loop" uses for `seconds` of source in bars of `beatsPerBar` quarter notes (M6 review
// M11: the signature at the clip's start): with a detected tempo (bpm > 0) the whole number of bars nearest to it;
// without, the power of two (1 … 64) whose tempo is nearest to 120 BPM. Always within kMinBpm … kMaxBpm when one is.
int32_t loopBarsFor(double seconds, double bpm, double beatsPerBar = 4.0);
// AC.look: the transpose knob's readout: steps "+7 stp", whole semitones "+7 st", cents "+386.3 ¢", a ratio with its
// true size "5/4 · 386.3 ¢" (`cents`: the resolved size; only a ratio shows it).
std::string transposeReadout(const doc::AudioTranspose& t, double cents);
// T6.8: the warp modes' names, index = doc::AudioWarp (the chips' texts in the Clip View).
inline constexpr const char* kWarpModeNames[] = {"Off", "Re-Pitch", "Beats", "Tones", "Texture", "Complex", "Complex Pro"};

class AudioClipView : public ui::Widget {
public:
  explicit AudioClipView(ViewContext& ctx);
  ~AudioClipView() override;

  bool hasClip() const noexcept { return clip_ != nullptr; }
  const doc::ClipRef& clipRef() const noexcept { return ref_; }
  const doc::AudioClip* clip() const noexcept { return clip_.get(); }
  // ZW.1: shows `clips` (audio clips, the first one leads; those that went are passed over) with `highlight` (song ticks;
  // one clip) instead of the detail clip, stacked, the view fitted; clearClips goes back to the detail clip, docked.
  // ZW.5: `group`: they are the audio clips one track has in that stretch of the song: shown side by side, magnified (it stays
  // on the stretch as clips there are cut or go). ZW.7: `stays`: the stretch it shows already, as its clips lie now: the view
  // stays zoomed as it is, and so does what is edited.
  void showClips(std::span<const doc::ClipRef> clips, std::optional<TickRange> highlight, std::optional<TickRange> group = std::nullopt, bool stays = false);
  void setHighlight(std::optional<TickRange> h);
  bool grouped() const noexcept { return group_.has_value(); }
  std::span<const doc::ClipRef> groupClips() const noexcept { return groupClips_; }
  // The group's clip that is edited alone (null: all of them), and choosing it.
  const std::optional<doc::ClipRef>& active() const noexcept { return active_; }
  void activate(std::optional<doc::ClipRef> clip);
  // ZW.7: the ones edited when it is several but not all (else empty), and taking what the arrangement has selected of them.
  std::span<const doc::ClipRef> chosen() const noexcept { return chosen_; }
  void followSelection();
  // ZW.4: the selection is changing because of a press in the panel itself.
  bool picking() const noexcept { return picking_; }
  void clearClips();
  std::span<const doc::ClipRef> clips() const noexcept { return targets_; }
  bool several() const noexcept { return targets_.size() > 1; }
  // Stacked: the cards' row (logical px): its height, and the width at which no card is scaled down.
  static constexpr float kCardsH = 132.0f;
  float cardsWidth() const;
  // "kick.wav · 44.1 kHz · 16-bit · stereo · 2.50 s" (one clip), as the docked box's two lines say.
  std::string fileLine() const;

  // --- edits (also what the controls do; tests call them directly) ---
  bool setGain(float db);
  bool setTranspose(std::string_view text);  // false: not a transpose (status line)
  bool setTranspose(const doc::AudioTranspose& t);  // AC.look: the knob's exact value
  // AC.look: the transpose `count` steps (octave: octaves, AC.fix) up (dir > 0) or down from the clip's, as the knob's keys do;
  // nullopt when it would leave ±kMaxTransposeCents. And the cents a transpose resolves to in the clip's tuning.
  std::optional<doc::AudioTranspose> steppedTranspose(int dir, bool octave, int count = 1) const;
  double transposeCents(const doc::AudioTranspose& t) const;
  // The degree of the clip's tuning nearest `cents` (a Steps transpose; no tuning: semitones).
  doc::AudioTranspose nearestStep(double cents) const;
  bool setDetune(float cents);
  bool setReverse(bool on);
  bool setWarp(doc::AudioWarp warp);
  bool setSourceBpm(double bpm);
  bool scaleSourceBpm(double factor);  // T6.8: :2 / *2
  bool setLoopEnabled(bool on);
  bool setFadesMs(double inMs, double outMs);
  bool setWarpParams(const doc::WarpParams& p);  // T6.8
  // T6.8: the warp commands (also the context menu's). `content`: a content tick of the clip.
  bool warpFromHere(Ticks content);
  bool warpAsLoop();
  double beatsPerBarAtClip() const;  // quarter notes per bar at the clip's start (M11)
  bool removeWarpMarker(size_t index);
  void quantize(bool settings);  // QZ.1: Ctrl+U; `settings`: Ctrl+Shift+U
  // The tempo the warp commands use: the sample's detected tempo when confident (>= 0.6), else 0.
  double detectedBpm();

  // --- geometry (device px; tests script pointer input with these) ---
  ui::IRect sampleRect() const noexcept;    // the waveform
  ui::IRect rulerRect() const noexcept;     // the strip above it (marker, brace)
  float xOfFrame(double frame) const noexcept;
  // ZW.1: [x0, x1] of the highlighted part (nullopt: none, or it is the whole clip).
  std::optional<std::pair<float, float>> highlightX() const noexcept;
  // WF.1: the time ruler under the strip (a drag on it scrolls and zooms the view, a double-click shows everything), and
  // the view: the fractions z0 … z1 of the whole sample (a warped clip: of its content axis) the display shows, and
  // the stats of the last paint: its waveform's (the level or the samples, the curve, the dots), the transients it went
  // through (those in view). ZW.8: and how many of its columns (one per px, in the played part's ink or the rest's) came
  // from the sample itself, from the clip's render and from its render before (stretched, while a new one is `rendering`);
  // several clips: of all of them.
  ui::IRect timeRulerRect() const noexcept;
  struct SampleView {
    double z0 = 0.0, z1 = 1.0;
    ui::WaveformStats signal;
    uint32_t onsets = 0;
    uint32_t fromFile = 0, fromRender = 0, fromLast = 0;
    bool rendering = false;
  };
  SampleView sampleView() const noexcept;
  double startMarkerFrame() const noexcept;  // where the start marker is drawn
  // T6.8: the warp strip (warped clips; empty otherwise), x of a content tick (warped) and of warp marker i.
  ui::IRect warpStripRect() const noexcept;
  float xOfContent(double content) const noexcept;
  float warpMarkerX(size_t i) const noexcept;
  int32_t selectedWarpMarker() const noexcept;  // −1: none
  // Opens the sample's context menu at device position `at` (what a right-click there does).
  ui::Menu* openSampleMenu(ui::Vec2 at);
  ui::Widget& box() noexcept { return *box_; }

  // ZW.4: the song tick a click at device x picks, unsnapped (nullopt: the clip does not play that part); x of a song tick.
  std::optional<Ticks> songAtX(float x) const noexcept;
  float xOfSong(Ticks t) const noexcept;
  std::optional<Ticks> playheadTick() const noexcept;  // where its line stands (nullopt: none; ZW.5: of one clip alone)

  void paint(ui::PaintContext& ctx) override;
  void arrange(ui::LayoutPass& pass) override;
  void onTimer(uint32_t id) override;  // the playhead's next step
  bool onKey(const ui::KeyEvent& e) override;  // Esc cancels a marker / loop drag (M5 review M8)
  bool dragging() const noexcept;

  // Internal (the display).
  ViewContext& context() noexcept { return ctx_; }
  void refresh();

private:
  friend class audio_clip::SampleDisplay;
  friend class GroupDisplay;
  friend class audio_clip::TransposeKnob;
  bool dispatch(const doc::ops::EditResult& e, std::string_view what);
  void bindGesture(ui::ValueControl& c, std::string label, std::function<void(double)> apply);
  // ZW.2: what the controls edit (the targets, else the clip shown), and an edit of each from a control at `v`: `read` is
  // a clip's own value, `edit` makes its edit. The clips move from where the gesture found them (base_).
  std::span<const doc::ClipRef> edited() const noexcept { return targets_.empty() ? std::span<const doc::ClipRef>(&ref_, 1) : std::span<const doc::ClipRef>(targets_); }
  using Read = std::function<double(const doc::AudioClip&)>;
  using EditOne = std::function<doc::ops::EditResult(const doc::Project&, const doc::ClipRef&, const doc::AudioClip&, double)>;
  void turn(const ui::ValueControl& c, double v, std::string_view what, const Read& read, const EditOne& edit);
  void turnTranspose();
  void captureBase();
  void dropBase() noexcept;
  void refreshSeveral();
  void setStacked(bool on);
  void refreshPlayhead();
  void panGroup(float dx);
  bool wheelGroup(const ui::PointerEvent& e);
  void paintGroupGrid(ui::PaintContext& ctx, const ui::IRect& over, const HitLines& hits) const;
  void openAlone(const doc::ClipRef& clip);
  bool cutAtInsert(ui::ActionIndex split);

  ViewContext& ctx_;
  // ZW.1 / ZW.2: the clips given (empty: the detail clip), the part highlighted, the clips and their tunings as the
  // control gesture that runs found them.
  std::vector<doc::ClipRef> targets_;
  std::optional<TickRange> highlight_;
  bool stacked_ = false;
  std::optional<TickRange> group_;  // ZW.5: the stretch of groupTrack_ shown, its clips now, the one edited alone
  doc::TrackId groupTrack_{};
  std::vector<doc::ClipRef> groupClips_;
  std::optional<doc::ClipRef> active_;
  std::vector<doc::ClipRef> chosen_;  // ZW.7
  bool staying_ = false;              // (in showClips)
  GroupDisplay* groupView_ = nullptr;
  bool picking_ = false;        // ZW.4: the selection changes because of a pick in the display: its view stays
  uint32_t playheadTimer_ = 0;  // ZW.4: while playing and shown
  doc::Snapshot baseDoc_;  // (holds base_)
  std::vector<const doc::AudioClip*> base_;
  std::vector<std::optional<tuning::Tuning>> baseTunings_;  // (several clips, a transpose turned)
  doc::ClipRef ref_{};
  doc::AudioClipPtr clip_;
  doc::Snapshot snap_;
  ViewContext::Subscription docSub_, viewSub_;
  // Probe of the clip's file (bits, container), cached per resolved path.
  std::string probedPath_;
  uint16_t bits_ = 0;
  std::string container_;

  ui::Widget* box_ = nullptr;
  audio_clip::CardFlow* flow_ = nullptr;  // AC.fix: the cards (Clip, Warp, the mode's), in columns when short
  audio_clip::SampleDisplay* display_ = nullptr;
  ui::Label* name_ = nullptr;
  ui::Label* file_ = nullptr;
  ui::Label* format_ = nullptr;
  // AC.look: the clip's tuning (built on refresh; nullopt: none resolves): the transpose knob's steps.
  std::optional<tuning::Tuning> tuning_;
  audio_clip::TransposeKnob* transpose_ = nullptr;
  audio_clip::ClipKnob *detune_ = nullptr, *gain_ = nullptr;
  audio_clip::Chip* reverse_ = nullptr;
  audio_clip::FillBox *fadeIn_ = nullptr, *fadeOut_ = nullptr;
  audio_clip::Chip* warp_[7] = {};  // index = doc::AudioWarp
  audio_clip::FillBox* bpm_ = nullptr;
  audio_clip::Chip *halve_ = nullptr, *double_ = nullptr;  // T6.8
  audio_clip::Chip* loop_ = nullptr;
  // T6.8: the mode card (titled with the mode; shown when the mode has settings) and its controls.
  audio_clip::Section* mode_ = nullptr;
  ui::Widget* clipCard_ = nullptr;  // (ZW.2: wider for several clips, whose readouts are ranges)
  float modeW_ = -1.0f;  // AC.fix: the mode card's width in a column of its own (0: hidden), as last given to flow_
  ui::Widget* beatsCol_ = nullptr;
  audio_clip::Chip* preserve_[5] = {};   // Transients, 1/4, 1/8, 1/16, 1/32
  audio_clip::Chip* beatsLoop_[3] = {};  // Off, Forward, Back-Fwd
  audio_clip::ClipKnob *beatsEnv_ = nullptr, *grain_ = nullptr, *flux_ = nullptr, *formants_ = nullptr, *envOrder_ = nullptr;
};

// Adds the audio clip view to the shell's ClipDetail slot (next to the piano roll; one line in installDefaultContent), with
// the sample window it can move into (audio_clip/sample_window.cpp).
AudioClipView& installAudioClipView(Shell& shell);
AudioClipView* findAudioClipView(Shell& shell);

}  // namespace pq::views
