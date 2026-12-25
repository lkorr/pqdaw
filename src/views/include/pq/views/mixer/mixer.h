#pragma once

// Track mixer (T3.10, SPEC §9.3): the mixer section of the arrangement's track headers and the basic mixer view
// (Ctrl+Alt+M), both built from one widget, MixerStrip, in two layouts.
//
// Header layout (RT.4; logical px, one 20 px line per row height; Live 12's arrangement header, condensed): the strip
// covers the header right of the group stripes; the name column holds the title (the header's) and the controls
// under it, the side column (kHeaderSideWidth, at the right edge) the toggles, routing and the meter:
//   line 0  [ 2 Audio (title)          ] ║ [ activator ][ S ][ arm ● | Pre/Post ]  ▌meter
//   line 1  [ volume ][ pan ]            ║ [ output routing ▾ ]                     ▌
//   line 2  [ Audio From ▾ ][ channel ▾ ] ║ [ Monitor ▾ ]                             ▌   (audio tracks)
//           [ tuning chip ]                                                            (MIDI tracks and groups)
//   line 3+ [ A send ][ B send ][ C send ] …                                           ▌   (returns: from line 2)
// The tuning chip is the header's (TrackHeader::chipSection); in automation mode the header's parameter chooser takes
// the name column's line 2 (setInputLineHidden). No Input / Resampling show no channel. Lines that do not fit the row
// height are hidden from the bottom (Live shows more of the mixer as a track grows; the default track height shows
// lines 0-2). Groups have no arm, returns show their letter and a Pre/Post switch instead, the master has volume,
// pan and its meter only.
//
// Mixer view (ShellSlot::Mixer, toggled with Ctrl+Alt+M; it takes the track area while shown): one vertical strip
// per visible track (members of folded groups hidden, like the arrangement), then the returns, the master pinned at
// the right. Strip: name in the track colour, output, tuning, sends, pan, volume box, fader + meter, activator,
// solo, arm. T6.4: a MIDI track's strip starts with its input section: MIDI From (All Ins / a port / the Computer
// Keyboard / No Input), the channel and the note input (Keys / Hz, with the key map), Monitor (In / Auto / Off). RT.3: an
// audio track's strip starts with Audio From, its channel and Monitor (pq/views/mixer/audio_from.h).
//
// Bar layout (VS.34): a strip of the small mixer along the Visualizer's bottom (views/src/visualizer/source_bar.h): volume,
// pan, activator, solo and the meter. Its name is the bar's own (a click on it chooses what is shown); a click on the strip
// selects nothing. mixer_metrics::kBar… and MixerStrip::arrangeBar are all there is of its look.
//   a channel   [ name          ]     in a low window one line   [ name  ▌ [ volume ][ 1 ][ S ] ]
//               ┃ ▌ [ volume ]
//               ╪ ▌ [ pan    ]
//               ┃ ▌ [ 1 ][ S ]        (higher, the fader and the meter are longer)
//
// Automation (T3.15): an automated control carries a small red marker in its corner (grey while the automation is
// overridden by a hand-made change, ViewContext::automationOverridden), as in Live.
//
// Behaviour (Ableton): the activator is the track's mute (Q15: a Param, no recompile; clicking it toggles every
// selected track when its own track is selected, like `0`); Solo is exclusive, Ctrl-click adds (doc::ops::soloTrack);
// arm likewise. Volume, pan and send boxes are Live number boxes (vertical drag, Shift fine, Ctrl+click or Enter to type,
// double-click / Delete = default) and the mixer view's fader; each drag / type-in / key is one store gesture = one undo step whose
// ChangeSet is paramOnly. The output chooser lists Master, the groups the track may feed, and Sends Only
// (Structural). The tuning chip is T3.14's TuningChip for the track (its main tuning's colour; a click opens the MOS
// wheel popover for the track); a right-click opens the assignment menu (Inherit / a main tuning / MOS Wheel…).
//
// Meters: PQ Meter-style ui::Meter per strip, fed from a plain-data MeterSource (the app implements it over the
// engine's taps, T3.17). The views poll it on the tree's readout grid (OP.2: Widget::requestReadoutTimer, 30 Hz by
// default) only while it reports live(): one batched
// read for every strip, and a meter repaints only when a drawn pixel changes, so a stopped project costs nothing.
//
// Solo semantics for the sound live in pq/document/audibility.h (effectiveAudible), shared with T3.17's lowering.
//
// Theme: group `mixer.*` (sampled from the user's Live 12 screenshot, Q47). UI thread only; nothing here is RT-safe.

#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/model.h"
#include "pq/ui/controls.h"
#include "pq/ui/widget.h"
#include "pq/views/view_context.h"

namespace pq::views {

class Shell;
class MixerController;

// ---- meters --------------------------------------------------------------------------------------------------------

// Where the meters' levels come from. Plain data in, plain data out: the views never see the engine.
class MeterSource {
public:
  virtual ~MeterSource() = default;
  // True while levels may be above silence (transport running, tails decaying, monitoring). The views poll only
  // then; after it turns false they read once more (to show the silence) and stop.
  virtual bool live() const noexcept = 0;
  // Levels for `ids` into `out` (same size): one call per poll for every strip. Unknown ids read as silence.
  virtual void read(std::span<const doc::TrackId> ids, std::span<ui::MeterLevels> out) noexcept = 0;
  // Clears a track's clip lamps (they latch until clicked, as in Live; T4.16-fix1). The next read shows it.
  virtual void resetClip(doc::TrackId /*id*/) noexcept {}
};

// Fixed levels per track (tests, screenshot scenes, benchmarks).
class FixedMeterSource final : public MeterSource {
public:
  void set(doc::TrackId id, const ui::MeterLevels& l);
  void setLive(bool live) noexcept { live_ = live; }
  bool live() const noexcept override { return live_; }
  void read(std::span<const doc::TrackId> ids, std::span<ui::MeterLevels> out) noexcept override;
  void resetClip(doc::TrackId id) noexcept override;
  uint64_t reads() const noexcept { return reads_; }

private:
  std::vector<std::pair<doc::TrackId, ui::MeterLevels>> levels_;  // sorted by id
  bool live_ = false;
  uint64_t reads_ = 0;
};

namespace mixer_metrics {
inline constexpr float kHeaderSideWidth = 110.0f;  // the header's side column (ArrangementView::setHeaderSideWidth)
inline constexpr float kLine = 20.0f;               // one header line
inline constexpr float kBoxTop = 3.0f;              // box offset inside a line
inline constexpr float kBox = 14.0f;                // box height
inline constexpr float kStripWidth = 80.0f;         // a mixer-view strip
// VS.34: a strip of the Visualizer's bar: a channel's height (at first, and at most: the bar's upper edge is dragged) and
// the widths it has with many strips and with few; the same of the one line.
inline constexpr float kBarChannelH = 64.0f, kBarChannelMostH = 140.0f, kBarChannelW = 86.0f, kBarChannelMostW = 104.0f;
inline constexpr float kBarLineH = 22.0f, kBarLineW = 150.0f, kBarLineMostW = 176.0f;
inline constexpr float kBarNameH = 17.0f;           // a channel's name
// BR22.A: the header's send boxes, kSendsPerLine to a line of the name column, always show. A row tall enough has them
// under the input line (tuning chip / Audio From, line 2; a return has none, so from line 2); a lower one has them ON
// line 2, the input line's controls hidden. Automation mode's parameter chooser (`chooser`) keeps line 2 where a main
// track's row has a line 2 at all; the send lines that then do not fit come back with the mode off or a taller row.
// headerSendLine: the line they start on in a row `rowH` logical px high.
inline constexpr size_t kSendsPerLine = 3;
constexpr float headerSendLines(size_t sends) noexcept { return static_cast<float>((sends + kSendsPerLine - 1) / kSendsPerLine); }
constexpr float headerSendLine(bool isReturn, size_t sends, float rowH, bool chooser) noexcept {
  const bool both = rowH >= (3.0f + headerSendLines(sends)) * kLine;
  if (isReturn) return chooser && both ? 3.0f : 2.0f;
  return both || (chooser && rowH >= 3.0f * kLine) ? 3.0f : 2.0f;
}
}  // namespace mixer_metrics

// ---- value mapping ---------------------------------------------------------------------------------------------------

// The volume boxes and faders work on a fader position in [0, 1]: dB = 6 + 40·log10(pos) (an amplitude-squared law:
// 0 dB at 0.708, −20 dB at 0.282), clamped to [kMinVolumeDb, kMaxVolumeDb]; positions at or below −70 dB read −inf.
double volumeToFader(double db) noexcept;
double faderToVolume(double pos) noexcept;
// "-inf", "-12.0", "0.0", "6.0" (Live shows the number without its unit in the boxes).
std::string formatVolume(double db);
// Pan in [−1, 1] as Live shows it: "C", "25L", "50R".
std::string formatPan(double pan);
// Type-in parsers ("-inf" / "-12" / "-12 dB"; "C" / "25L" / "50R" / "-25"). nullopt = unparsable.
std::optional<double> parseVolume(std::string_view text);
std::optional<double> parsePan(std::string_view text);

// ---- strip ---------------------------------------------------------------------------------------------------------

enum class StripLayout : uint8_t { Header, Vertical, Bar };

class MixerStrip : public ui::Widget {
public:
  MixerStrip(std::string name, std::shared_ptr<MixerController> controller, StripLayout layout);
  ~MixerStrip() override;

  // Shows `track` of project `p` (its kind decides which controls exist). Cheap when nothing changed: controls are
  // updated in place and repaint only when their value changes; a control the user is dragging is left alone.
  void bind(const doc::Project& p, const doc::Track& track);
  doc::TrackId trackId() const noexcept { return id_; }
  doc::TrackKind kind() const noexcept { return kind_; }
  StripLayout layoutKind() const noexcept { return layout_; }

  // The strip's controls (tests). Null when the track kind has none.
  ui::DragBox* volume() const noexcept { return volume_; }
  ui::Fader* fader() const noexcept { return fader_; }
  ui::DragBox* pan() const noexcept { return pan_; }
  ui::Toggle* activator() const noexcept { return activator_; }
  ui::Toggle* solo() const noexcept { return solo_; }
  ui::Toggle* arm() const noexcept { return arm_; }
  ui::Toggle* post() const noexcept { return post_; }
  size_t sendCount() const noexcept { return sends_.size(); }
  ui::DragBox* send(size_t i) const noexcept { return i < sends_.size() ? sends_[i].box : nullptr; }
  doc::TrackId sendTarget(size_t i) const noexcept { return i < sends_.size() ? sends_[i].target : doc::TrackId{}; }
  ui::Control* output() const noexcept { return output_; }
  // T6.4: a MIDI track's input section (mixer view only; null otherwise).
  ui::Control* midiIn() const noexcept { return midiIn_; }
  // RT.3 (both layouts): an audio track's Audio From chooser and the channel chooser under it (pq/views/mixer/audio_from.h;
  // the channel hidden for No Input and Resampling), then Monitor.
  ui::Control* audioIn() const noexcept { return audioIn_; }
  ui::Control* audioChannel() const noexcept { return audioChannel_; }
  ui::Control* midiChannel() const noexcept { return channel_; }
  ui::Control* noteInput() const noexcept { return noteInput_; }
  ui::Control* monitor() const noexcept { return monitor_; }
  // T6.6 (mixer view, every track but the master): Track Delay and the track's latency readout.
  ui::DragBox* trackDelay() const noexcept { return delay_; }
  ui::Label* latency() const noexcept { return latency_; }
  // Re-reads the latency readout from the transport (bind and the meter poll call it). M6 review L21: the readout
  // shows only a latency that is not zero ("Lat 5.3 ms"); the row is there while any strip shows one.
  void refreshLatency();
  bool hasLatency() const noexcept { return latencyShown_ != 0.0 && latencyShown_ != -1.0; }
  // The mixer view's input / output / tuning rows this strip fills (M6 review L21: the rest stay empty).
  int32_t ioRowCount() const noexcept;
  ui::Control* tuningChip() const noexcept { return chip_; }
  ui::Meter* meter() const noexcept { return meter_; }
  const std::string& title() const noexcept { return title_; }
  // RT.4 (header layout): hides the name column's input line (an audio track's Audio From and channel) while the
  // arrangement's automation-mode parameter chooser takes it (set by installMixer's header decorator).
  void setInputLineHidden(bool hidden);
  void setSelected(bool on);  // BR25.B (vertical layout): the track is a selected one (the mixer view says it)
  bool selected() const noexcept { return selected_; }
  // VS.34 (bar layout). Where the name goes that the bar draws.
  ui::IRect nameRect() const noexcept;
  // The meter is read while this is on (the bar is on the screen). The headers' and the mixer view's know by themselves.
  void setMetered(bool on) noexcept { metered_ = on; }
  bool metered() const noexcept { return metered_; }
  // The track is gone, the strip not yet (it may be the one that is held): what is done to it goes nowhere. Until bind().
  void letGo() noexcept { live_ = false; }
  std::function<void()> onWorked;  // a value was turned with the pointer and let go (a click, to type one: not that)

  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  // T3.15: Live's automation marker on automated controls (red; grey while overridden).
  void paintOver(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  // MM.1: the mappable param of the control at `pos` (volume, pan, activator, a send).
  std::optional<doc::ParamRef> paramAt(ui::Vec2 pos) const;
  // Automated / overridden controls (bit 0 volume, 1 pan, 2 activator, 3 + i send i), for tests.
  uint32_t automatedMask() const noexcept { return automated_; }
  uint32_t overriddenMask() const noexcept { return overridden_; }

private:
  struct SendBox {
    doc::TrackId target;
    ui::DragBox* box = nullptr;
  };
  void build(doc::TrackKind kind);
  void syncSends(const doc::Project& p, const doc::Track& t);
  void resyncToggles();  // after a toggle's edit: the document's state (a refused edit flips the button back)
  void arrangeHeader(ui::LayoutPass& pass);
  void arrangeVertical(ui::LayoutPass& pass);
  void arrangeBar(ui::LayoutPass& pass);
  void change(const doc::Command& c);  // volume and pan, while the track is there
  void paintMidiMap(ui::PaintContext& ctx);  // MM.1

  std::shared_ptr<MixerController> ctl_;
  StripLayout layout_;
  doc::TrackId id_;
  doc::TrackKind kind_ = doc::TrackKind::Midi;
  bool built_ = false;
  std::string title_;  // vertical strips: the track name
  uint32_t colour_ = 0;
  ui::DragBox* volume_ = nullptr;
  ui::Fader* fader_ = nullptr;
  ui::DragBox* pan_ = nullptr;
  ui::Toggle* activator_ = nullptr;
  ui::Toggle* solo_ = nullptr;
  ui::Toggle* arm_ = nullptr;
  ui::Toggle* post_ = nullptr;
  std::vector<SendBox> sends_;
  ui::Control* output_ = nullptr;
  ui::Control *midiIn_ = nullptr, *channel_ = nullptr, *noteInput_ = nullptr, *monitor_ = nullptr;  // T6.4
  ui::Control* audioIn_ = nullptr;       // T6.7; RT.3: Audio From
  ui::Control* audioChannel_ = nullptr;  // RT.3
  bool audioChannelShown_ = true;
  bool inputLineHidden_ = false;  // RT.4
  bool selected_ = false;         // BR25.B
  ui::DragBox* delay_ = nullptr;  // T6.6
  ui::Label* latency_ = nullptr;
  double latencyShown_ = -1.0;
  ui::Control* chip_ = nullptr;
  ui::Meter* meter_ = nullptr;
  ui::Widget* mark_ = nullptr;  // AF.5 (vertical layout, MIDI and audio tracks): a RenderMark, in the title
  ui::Widget* reason_ = nullptr;  // ... with it: a RenderReason
  uint32_t automated_ = 0;   // T3.15
  uint32_t overridden_ = 0;
  bool metered_ = false, live_ = true, turned_ = false;  // VS.34 (turned_: since the gesture began)
};

// ---- mixer view ----------------------------------------------------------------------------------------------------

class MixerView : public ui::Widget {
public:
  MixerView(ViewContext& ctx, std::shared_ptr<MixerController> controller);
  ~MixerView() override;

  // Ctrl+Alt+M (view.toggleMixer): shows / hides the view (the arrangement takes the track area back).
  bool shown() const noexcept;
  void setShown(bool on);
  void toggle() { setShown(!shown()); }
  // Strips in display order: tracks (folded groups' members hidden), returns, then the master.
  std::span<MixerStrip* const> strips() const noexcept { return strips_; }
  MixerStrip* strip(doc::TrackId id) const noexcept;

  // The meter feed, the polling and one poll now of the shell's MixerController (below: setMeterSource), as every strip has them.
  void setMeterSource(MeterSource* source);
  // BR.V: full syncs made (every strip bound and placed again; tests: a knob or fader drag makes none).
  uint64_t syncs() const noexcept { return syncs_; }
  // Polls the source now (and keeps polling while it is live).
  void wakeMeters();
  // One poll now: a batched read for every strip's meter (benchmarks, tests). True while the source is live.
  bool pollMeters();
  MixerController& controller() const noexcept { return *ctl_; }

  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;

private:
  void sync();
  void syncSelected();  // BR25.B: which strips are marked
  void onDocument(const doc::StoreEvent& e);
  uint64_t foldStamp() const;
  ViewContext& ctx_;
  std::shared_ptr<MixerController> ctl_;
  ViewContext::Subscription docSub_, viewSub_;
  ui::ScrollView* scroll_ = nullptr;
  ui::Widget* row_ = nullptr;   // the scroll view's content
  ui::Widget* pinned_ = nullptr;  // the master strip's host at the right
  std::vector<MixerStrip*> strips_;
  bool stale_ = true;
  uint64_t syncs_ = 0;
  uint64_t folds_ = 0;  // foldStamp() at the last sync
};

// Installs the mixer: its MixerController (the shell's: every strip shares it, whichever view it is in, and it reads the
// meters; ViewContext::mixer finds it), the arrangement headers' mixer section (through ArrangementView::setHeaderDecorator),
// and the mixer view in ShellSlot::Mixer with the view.toggleMixer action. SV.1: that view is SHELVED (pq/views/shelved.h):
// it is not made. Call after installArrangement.
void installMixer(Shell& shell);
// The installed mixer view (nullptr when none: while it is shelved).
MixerView* findMixer(const Shell& shell) noexcept;
// The meter feed of every strip of the mixer of `ctx`'s shell (null: no meters; the app sets it, T3.17). Not owned. Nothing
// without a shell with a mixer.
void setMeterSource(ViewContext& ctx, MeterSource* source);

}  // namespace pq::views
