#pragma once

// The mixer's private parts (T3.10): the controller shared by every strip (edits, gestures, labels, meters) and the
// Live-styled controls the strips are made of.

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/document/edit_core.h"
#include "pq/ui/controls.h"
#include "pq/ui/overlay.h"
#include "pq/views/mixer/mixer.h"
#include "pq/views/mos_wheel/mos_wheel.h"

namespace pq::views {

class MeterPoll;

// Shared by every strip (header, mixer view, the Visualizer's bar) through a shared_ptr, so strips may outlive the mixer view
// (the arrangement's headers are destroyed whenever the tree goes). installMixer makes the one of its shell; ViewContext::mixer
// finds it.
class MixerController {
public:
  explicit MixerController(ViewContext& ctx) : ctx(ctx) {}
  ViewContext& ctx;

  // --- edits (each one undo step; failures go to the status line) ---
  bool apply(const doc::ops::EditResult& e, std::string_view what);
  // A value drag: one store gesture from the first change to the release.
  void beginGesture(std::string_view label);
  void cancelGesture();  // Esc / focus lost: the store gesture is dropped (no history entry)
  void change(const doc::Command& c);
  void endGesture();
  // The activator of `id`: toggles every selected track when `id` is selected (like `0`), else just `id`.
  void activatorClicked(doc::TrackId id);
  // Hooks set by installMixer from the arrangement (null without one).
  std::function<std::vector<doc::TrackId>()> selectedTracks;
  std::function<void(doc::TrackId, ui::Mods)> selectTrack;

  // --- labels ---
  // Live's track number (main tree, depth-first, 1-based) or a return's letter; empty for the master. Cached per
  // snapshot.
  std::string_view activatorLabel(const doc::Snapshot& s, doc::TrackId id);

  // --- output chooser ---
  void openOutputMenu(ui::Widget& chooser, doc::TrackId id);
  // --- T6.4: a MIDI track's input section (mixer view): MIDI From, channel, note input (Keys / Hz), Monitor ---
  void openMidiInMenu(ui::Widget& chooser, doc::TrackId id);
  void openChannelMenu(ui::Widget& chooser, doc::TrackId id);
  void openNoteInputMenu(ui::Widget& chooser, doc::TrackId id);
  void openMonitorMenu(ui::Widget& chooser, doc::TrackId id);
  void openAudioInMenu(ui::Widget& chooser, doc::TrackId id);       // T6.7; RT.3: Audio From
  void openAudioChannelMenu(ui::Widget& chooser, doc::TrackId id);  // RT.3

  // --- M6 review L21: the mixer view's shared rows, so send / pan / volume line up across track, group, return and
  // master strips (a strip leaves the cells it has no control for empty). Set by MixerView::sync.
  struct VerticalRows {
    int32_t io = 0;                      // input / output / tuning rows: the most any strip has
    bool latency = false;                // the latency row: shown while any strip's latency is not zero
    std::vector<doc::TrackId> returns;   // one send row per return, in order
  } rows;
  // Recomputes `rows.latency` from the vertical strips; true when it changed (the strips need a new arrange).
  bool updateLatencyRow();

  // BR.V, VS.34: whether a strip can look different after a document change at all; and if it leaves the strips as they are,
  // binds those it is about again and is done (true), or does nothing because it takes more (false: tracks, names, routing,
  // lanes). mixer_view.cpp says which is which.
  static bool concerns(const doc::StoreEvent& e);
  static bool rebind(const doc::StoreEvent& e, std::span<MixerStrip* const> strips);

  // --- meters ---
  void addStrip(MixerStrip* s);
  void removeStrip(MixerStrip* s) noexcept;
  MeterSource* source = nullptr;
  void setSource(MeterSource* s);
  void wakeMeters();  // polls the source now, and on while it is live
  MeterPoll* poll = nullptr;  // the shell's poll timer (null once destroyed)
  MixerView* view = nullptr;  // null: none (shelved: SV.1), or destroyed
  // Reads every registered strip's meter in one batch; true while the source is live (poll again).
  bool pollMeters();
  struct Stats {
    uint64_t polls = 0;
    uint64_t metersUpdated = 0;
  } stats;

private:
  bool gesture_ = false;
  doc::Snapshot labelsFor_;
  std::vector<std::pair<uint32_t, std::string>> labels_;  // sorted by raw id
  std::vector<MixerStrip*> strips_;
  std::vector<doc::TrackId> ids_;          // poll scratch
  std::vector<ui::MeterLevels> levels_;    // poll scratch
  ViewContext::Subscription viewSub_ = ctx.observe([this](uint32_t bits) {
    if (bits & (view_change::kTransport | view_change::kSignal)) wakeMeters();  // KB.3: a key / MIDI note while stopped
    // MM.1: MIDI Map mode on / off, a pick, a learn: the strips repaint their tints and labels.
    if (bits & view_change::kMidiMap)
      for (MixerStrip* s : strips_) s->markDirty();
  });
};

// The timer that reads the meters of all strips: a widget that shows nothing, in the mixer's slot for as long as the shell.
class MeterPoll final : public ui::Widget {
public:
  explicit MeterPoll(std::shared_ptr<MixerController> ctl);
  ~MeterPoll() override;
  void wake();
  void onTimer(uint32_t id) override;

private:
  std::shared_ptr<MixerController> ctl_;
  uint32_t timer_ = 0;
};

namespace mixer {

// VS.52: where a strip of StripLayout::Bar that is placed at `r` has its S (the Visualizer's Added has one, and is no track).
ui::IRect barSoloRect(const ui::IRect& r, ui::UiScale s) noexcept;

// Activator / Solo / Arm / Pre-Post in Live's header style (square, 1 px dark border, flat fills). Remembers the
// modifiers of the press that flipped it (Ctrl = additive solo / arm).
class LiveToggle : public ui::Toggle {
public:
  enum class Kind : uint8_t { Activator, Solo, Arm, Post, Added };  // Added: VS.52, an S that no drag across the others sets
  LiveToggle(std::string name, Kind kind);
  void setLabel(std::string_view s);
  void setSolo(bool heard, bool own);  // VS.19
  ui::Mods pressMods() const noexcept { return mods_; }
  void paint(ui::PaintContext& ctx) override;
  // T4.17 (Live): a press flips the toggle; dragging on across other tracks' toggles of the same kind (activator, solo,
  // arm) sets each one it crosses to the pressed one's new state (solo and arm additively), one undo step each.
  bool onPointer(const ui::PointerEvent& e) override;

private:
  Kind kind_;
  std::string label_;
  ui::Mods mods_ = 0;
  bool target_ = false;  // the state a drag-across sets
  bool apart_ = false;   // VS.19: what is heard is not what the project has soloed: lit as an outline, or the project's own that waits, faint
};

// A Live number box: the value as a bar (volume and sends from the left, pan from the centre) under the number.
class LiveBox : public ui::DragBox {
public:
  enum class Kind : uint8_t { Volume, Pan, Send, Delay };  // Delay: T6.6's Track Delay (ms, no bar)
  LiveBox(std::string name, Kind kind, std::string letter = {});
  void paint(ui::PaintContext& ctx) override;

private:
  // The letter / label and the value in `ink` (`label`: the letter's and the Delay label's base colour).
  void paintText(ui::PaintContext& ctx, ui::Rgba ink, ui::Rgba label) const;
  Kind kind_;
  std::string letter_;  // a send's return letter, drawn at the left
};

// A text field with a ▾ that opens a menu built on demand (output routing).
class Chooser : public ui::Control {
public:
  explicit Chooser(std::string name);
  void setText(std::string_view s);
  const std::string& text() const noexcept { return text_; }
  std::function<void(ui::Widget& self)> onOpen;
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;

private:
  std::string text_;
};

// The output chooser's text for a track.
std::string outputLabel(const doc::Project& p, const doc::Track& t);
// T6.4: the input section's chooser texts.
std::string midiInLabel(const doc::MidiInput& in);
std::string channelLabel(const doc::MidiInput& in);
std::string noteInputLabel(const doc::NoteInput& in);
std::string monitorLabel(doc::MonitorMode m);
// T3.14's tuning chip for a track (a left click opens the MOS wheel for the track's named tuning; TU.3: the right-click
// menu, choosing a tuning / Inherit / New Tuning, is TuningChip's).
class TrackTuningChip : public TuningChip {
public:
  TrackTuningChip(ViewContext& ctx, std::shared_ptr<MixerController> ctl) : TuningChip("tuning", ctx), ctl_(std::move(ctl)) {}
  void setTrack(doc::TrackId id) { setTarget(TuningTarget::forTrack(id)); }  // TU.3: the menu is TuningChip's

private:
  std::shared_ptr<MixerController> ctl_;
};

// The arrangement header's tuning chip (in TrackHeader::chipSection, created on first use; MIDI and group tracks
// only, emptied otherwise).
void bindHeaderChip(ui::Widget& section, const std::shared_ptr<MixerController>& ctl, const doc::Project& p, const doc::Track& t);

}  // namespace mixer

}  // namespace pq::views
