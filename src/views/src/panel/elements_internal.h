#pragma once

// GU.3: what the element kinds share (private to pq_views: elements.cpp, curve_element.cpp).

#include <algorithm>
#include <array>
#include <bit>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "pq/views/meta/paint_probe.h"
#include "pq/ui/fine_drag.h"
#include "pq/views/panel/element.h"
#include "pq/views/panel/glyphs.h"  // PU.1

namespace pq::views::devices {
class SpectrumFeed;
}

namespace pq::views::panel {

// AQ.9: the waker of an element's feed (sound after silence): its host polls the panel again. `host`: the element's own
// (it outlives the feed's hold).
inline std::function<void()> pollWaker(FaceHost* const& host) {
  return [&host] {
    if (host != nullptr) host->wakePoll();
  };
}

// How far back an element reads its trace tap (SpectrumFeed::acquire): the trace scopes' window (≥ the tracker's need at
// 48 kHz), and what a Plot takes per poll (more than a frame's worth at any rate).
inline constexpr uint32_t kTraceFrames = 1u << 15, kPlotFrames = 4096;

// GU.7 / DY.3: the newest kFrames frames (50 ms at 48 kHz) of a Signal binding's analysis feed (its tap's signal
// channels), for the meter and the transfer display's live level. The feed is acquired by a paint (acquire) and released
// when the element is hidden (release: PaintProbe, Element::setShown) or goes: an element that is not painted costs
// nothing. UI thread only.
class SignalWindow {
public:
  static constexpr uint32_t kFrames = 2400;
  SignalWindow() = default;
  SignalWindow(const SignalWindow&) = delete;
  SignalWindow& operator=(const SignalWindow&) = delete;
  ~SignalWindow() { release(); }
  void attach(FaceHost* host) noexcept { host_ = host; }  // whom sound after silence wakes
  void acquire(PanelTarget& t, const doc::Binding* b);
  void release();
  // Element::pollVoices: reads the newest window of a feed held when it moved (true; channel(0 / 1) then hold frames()
  // frames); false: nothing new.
  bool poll(PanelTarget& t, const doc::Binding* b);
  std::span<const float> channel(int c) const noexcept;
  // Element::voiceReader / animating.
  VoiceTapReader* reader(PanelTarget& t, const doc::Binding* b) const;
  bool live() const noexcept;
  bool acquired() const noexcept { return feed_ != nullptr; }

private:
  struct Reader final : VoiceTapReader {
    devices::SpectrumFeed* feed = nullptr;
    uint32_t read(std::span<FaceVoice>) override { return 0; }
    uint64_t serial() const noexcept override { return 0; }
    bool live() const noexcept override;
  };
  static devices::SpectrumFeed* feedOf(PanelTarget& t, const doc::Binding* b);
  FaceHost* host_ = nullptr;
  devices::SpectrumFeed* feed_ = nullptr;
  mutable Reader reader_;
  uint64_t end_ = 0;
  uint32_t got_ = 0, left_ = 0, right_ = 1;
  std::vector<float> buf_[4];
};

// "a|b|c" → {"a", "b", "c"} ("" → none).
std::vector<std::string> splitItems(std::string_view s);
// How many that makes: a condition asks a selection for it, on every pass over a panel (VS.27).
inline size_t itemCount(std::string_view s) noexcept { return s.empty() ? 0 : 1 + static_cast<size_t>(std::count(s.begin(), s.end(), '|')); }

// An element bound to values: their positions, a relative drag measured in device px from the press, one gesture.
class ValueElement : public Element {
public:
  using Element::Element;
  static constexpr size_t kSlots = 2;
  bool dragging() const noexcept override { return drag_ || depth_.active(); }
  bool holdsMoves() const noexcept override { return drag_ || depth_.active(); }
  void cancelDrag(PanelTarget& t) override;
  void describe(const PanelTarget& t, std::string& title, std::string& body) const override;
  void endWheel(PanelTarget& t) override;
  bool altPress(ui::Vec2 l, const PanelTarget& t, float pxPerUnit = 0.0f) const override { return depthAt(l, t, pxPerUnit).has_value(); }  // MD.2
  // SW.U4: keyboard focus: the device-panel keys (as after a press with valueGestures); the arrows step every kind that
  // has no keys of its own (a toggle, a menu, tabs: one step / item each).
  void keyFocus(PanelTarget& t) override {
    keys_ = true;
    endWheel(t);
  }
  bool onKey(const ui::KeyEvent& e, PanelTarget& t) override { return valueKey(e, t); }
  // MD.4: none for a slot whose arcs the kind draws itself (depthTrack), else the panel's generic ones.
  std::optional<DepthTrack> depthTrackFor(const doc::Binding& b, const ui::Rect& r) const override;

protected:
  double pos(const PanelTarget& t, size_t slot = 0) const;
  const BoundInfo& bound(const PanelTarget& t, size_t slot = 0) const;  // an unbound slot: an invalid one
  bool editable(const PanelTarget& t, size_t slot = 0) const;
  void startDrag(PanelTarget& t, const FacePointer& e, const char* label);
  void endDrag(PanelTarget& t);
  // A stepped binding's position rounded to its steps.
  double quantise(const PanelTarget& t, double p, size_t slot = 0) const;
  // Every move of a drag asks this before it reads drag_'s way: Shift pressed or let go starts all slots (their
  // positions, their ranges) anew at the values reached.
  void turned(const PanelTarget& t, const FacePointer& e);
  // The slot's position after a relative drag (dx, dy: the axis's weight, dy up; `axisPx` device px per whole range),
  // clamped. travelled: not clamped. TX.detent (pq/dsp/curve.h "Detents"): held at the bound curve's detents (with Shift
  // a tenth of the way, no detents). detentZone: the sticky zone's half width in position. stepped: a step from → to
  // that crosses a detent lands on it.
  double dragged(const PanelTarget& t, const FacePointer& e, size_t slot, float dx, float dy, double axisPx);
  double travelled(const PanelTarget& t, const FacePointer& e, size_t slot, float dx, float dy, double axisPx);
  static double detentZone(const FacePointer& e, double axisPx) noexcept;
  double stepped(const PanelTarget& t, double from, double to, size_t slot = 0) const;
  virtual std::string hint() const { return {}; }
  // GU.13: the DEVICE-PANEL GESTURES (FacePointer::valueGestures; the old device panel's knobs): a wheel notch steps the
  // binding by stepOf (a run of notches is one gesture: endWheel ends it), and after a press the keys — Delete /
  // Backspace: the default, Up / Down: a step (Shift: fine). true: used. BR.AA: Up / Down on any host (the canvas's
  // faces too, after a press on the control); a pitch control (curve unit Cents) steps a semitone, Shift its tuning's
  // period (PanelTarget::equaveCents).
  bool wheelStep(const FacePointer& e, PanelTarget& t);
  bool valueKey(const ui::KeyEvent& e, PanelTarget& t);
  double stepOf(const PanelTarget& t, bool fine) const;
  // Called first by a kind's onPointer: notes whether its host allows the gestures (a press) and ends a wheel run.
  void noteGestures(const FacePointer& e, PanelTarget& t);

  // ---- FD.12: the SPREAD TOOL (PanelTarget::spreadTool / spreadBand / laneTicks) on a round control: one at angle
  // a0 + sweep · position about `c` (sweep may be negative), its track of radius `r` and `width` ----
  struct Arc {
    ui::Vec2 c;
    float r, width, a0, sweep;
  };
  // LV.1: on a LINEAR control: position 0 at p0, 1 at p1 (element-local), the track `width` across; the band on `side`
  // of it (a unit vector across the track).
  struct Track {
    ui::Vec2 p0, p1;
    float width;
    ui::Vec2 side;
  };
  // A press with the tool on starts slot `slot`'s RANGE DRAG (true: taken; one gesture, one undo step): a drag along
  // `dir` (spreadMove; up for a round control) moves both ends out, against it in, by the same amount around All (SL.4:
  // in past zero width the ends cross, the lanes in reversed order; on a reversed range up narrows first); with
  // Ctrl only the end nearest the pointer (its angle on the arc, its place along the track; on a zero-width range: the
  // one the drag goes towards), free to cross the other. Shift: fine. A second slot's press during the drag joins it (the XY pad: x and y).
  bool spreadPress(const FacePointer& e, PanelTarget& t, const Arc& a, size_t slot = 0);
  bool spreadPress(const FacePointer& e, PanelTarget& t, const Track& k, size_t slot = 0);
  // A move of slot `slot`'s range drag (true: taken): |dir| · axisPx device px along dir (device axes) = the whole range.
  bool spreadMove(const FacePointer& e, PanelTarget& t, float axisPx, ui::Vec2 dir = {0.0f, -1.0f}, size_t slot = 0);
  // The band of the range outside the track and the lanes' ticks across it; the tool's ring while it is on.
  void paintLanes(ui::FacePainter& p, PanelTarget& t, const Arc& a, ui::Rgba accent, ui::Rgba ink, float scale, size_t slot = 0) const;
  // LV.1: the same along a linear track: the ticks across it, the band beside it (on k.side), the tool's outline round it.
  void paintLanes(ui::FacePainter& p, PanelTarget& t, const Track& k, ui::Rgba accent, ui::Rgba ink, float scale, size_t slot = 0) const;
  // LV.1: where a slot's knob position shows on the kind's travel (the tempo slider's sync: the note value's place on
  // the time scale); the position itself by default.
  virtual double lanePlace(const PanelTarget& /*t*/, size_t /*slot*/, double position) const { return position; }
  // BR22.E: the part of the travel the control shows (a zoomed arc: below 1): a step of the wheel is that much finer.
  virtual double viewWidth() const noexcept { return 1.0; }
  // LV.1: the hover info's spread line ("Spread 120 Hz … 480 Hz on 8 lanes."), empty without a spread.
  std::string spreadText(const PanelTarget& t, size_t slot = 0) const;
  // ---- MD.2: DEPTH ARCS on every value control (pq/views/depth_arcs.h: one drawer, one gesture) ----
  // Where slot `slot`'s arcs go (element-local units; nullopt: none). A kind with a continuous control says.
  virtual std::optional<DepthTrack> depthTrack(size_t /*slot*/) const { return std::nullopt; }
  // Paints the arcs slot `slot` shows now (nothing on a ghost pass); returns whether there were any.
  bool paintDepth(ui::FacePainter& p, const ElementEnv& env, size_t slot = 0) const;
  // A Down on an arc: Alt flips its polarity, else the depth drag begins (true: taken). depthPointer: a Move / Up of
  // the running depth drag (true: taken).
  bool depthPress(const FacePointer& e, PanelTarget& t);
  bool depthPointer(const FacePointer& e, PanelTarget& t) { return depth_.pointer(e, t); }
  // Whether `l` lies on the arcs drawn last (a kind's hit area reaches them).
  bool depthCovers(ui::Vec2 l) const;
  struct DepthHit {
    size_t slot, arc;
  };
  std::optional<DepthHit> depthAt(ui::Vec2 l, const PanelTarget& t, float pxPerUnit = 0.0f) const;
  DepthArcDrag depth_;
  mutable std::array<uint32_t, kSlots> arcCount_{};  // the arcs drawn last per slot
  mutable float arcPpu_ = 0.0f;                      // MD.4: the device px per unit they were drawn at
  bool nearRings(ui::Vec2 l, size_t count, float pxPerUnit) const noexcept;

  bool spread_ = false;     // the drag sets the range (of the slots in spreadSlots_)
  uint8_t spreadSlots_ = 0;
  int spreadEnd_[kSlots] = {0, 0};  // 0 both ends; −1 lo, +1 hi (Ctrl); 2: Ctrl, not chosen yet
  double lo0_[kSlots] = {0.0, 0.0}, hi0_[kSlots] = {0.0, 0.0};
  // The range drag's start, the end chosen by Ctrl at knob position `p` (nullopt: no Ctrl); true: taken.
  bool spreadBegin(const FacePointer& e, PanelTarget& t, size_t slot, std::optional<double> p);

  bool drag_ = false;
  bool wheel_ = false, keys_ = false;
  double wheelPos_ = 0.0;
  ui::FineDrag way_;  // the drag's (its start_, lo0_, hi0_ belong to its start)
  double start_[kSlots] = {0.0, 0.0};
};

// GU.5b: the rich kinds (rich_elements.cpp: dial, arc, orbit), registered by registerGeneric through `reg`.
void registerRichElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                      std::span<const std::string_view> slots, float w, float h, ElementFactory f));

// GU.6: the embedded child panel (embed_element.cpp, kind doc::kEmbedKind).
void registerEmbedElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                      std::span<const std::string_view> slots, float w, float h, ElementFactory f));

// GU.7: the native engines' faces split into elements (engine_elements.cpp: drawtools, harmonics, wavetable, warpmode,
// envelope, scope, spectrum, spectrogram) and the meter.
void registerEngineElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                        std::span<const std::string_view> slots, float w, float h, ElementFactory f));

// EQ.4: the response and phase displays and the band type chooser (response_elements.cpp).
void registerResponseElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                          std::span<const std::string_view> slots, float w, float h, ElementFactory f));

// VS.45: a strip of items' fold and its bar (item_strip.cpp, kinds doc::kItemsKind, doc::kItemBarKind).
void registerItemStripElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                           std::span<const std::string_view> slots, float w, float h, ElementFactory f));

// DT.1: the tempo slider (tempo_slider.cpp, kind "temposlider").
void registerTempoSlider(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                     std::span<const std::string_view> slots, float w, float h, ElementFactory f));

// DY.2: the cable source picker (cable_source.cpp, kind "cablesource").
void registerCableSource(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                     std::span<const std::string_view> slots, float w, float h, ElementFactory f));

// DY.3: the transfer curve display (transfer_element.cpp, kind "transfer").
void registerTransferElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                         std::span<const std::string_view> slots, float w, float h, ElementFactory f));

// LF.1: the shape plot (plot_element.cpp, kind "plot").
void registerPlotElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                     std::span<const std::string_view> slots, float w, float h, ElementFactory f));

// MX.6: the Math module's equation box (math_element.cpp, kind "equation").
void registerMathElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                     std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// MX.11: the circuit area (circuit_element.cpp, kind "circuit").
// MX.12: the Math face's function plot (math_plot_element.cpp, kind "mathplot").
void registerMathPlotElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                         std::span<const std::string_view> slots, float w, float h, ElementFactory f));
void registerCircuitElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                        std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// FD.2: the lane modules' N chip (lane_element.cpp, kind "lanecount").
void registerResetElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                      std::span<const std::string_view> slots, float w, float h, ElementFactory f));  // MX.19
void registerMathLetterElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                           std::span<const std::string_view> slots, float w, float h, ElementFactory f));  // BR17.F
void registerLaneElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                     std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// FD.3: the Spread module's line and shape cells (spread_element.cpp, kinds "spread", "spreadshape").
void registerSpreadElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                        std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// LV.2: the Matrix's routing view (matrix_route.cpp, kind "matrixroute").
void registerMatrixRouteElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                            std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// CV.2: the Convolution Reverb's IR display and IR menu (conv_ir.cpp, kinds "convir", "convirmenu").
void registerConvElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                      std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// PS.1: a module's preset on its strip (preset_element.cpp, kind "presetmenu").
void registerPresetElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                       std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// SI.2: the pan curve drawn on a Stereo Image display (pan_curve.cpp, kind "pancurve").
void registerPanCurveElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                         std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// SI.7: the handle of a frequency below / above which a Stereo Image is mono (mono_edge.cpp, kind "monoedge").
void registerMonoEdgeElement(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                         std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// MB.2: the Multiband Split's filter display and band rows (crossover_element.cpp, kinds "crossover", "crossoverband").
void registerCrossoverElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                           std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// MC.1: the Multiband Compressor's level strip and remove button (level_strip_element.cpp, kinds "levelstrip", "bandremove").
void registerLevelStripElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                            std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// AP.6: the arpeggiator panel's kinds (arp_elements.cpp: presets, steplane, arppattern, arpbend, arppulse).
void registerArpElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                     std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// DR.4: the Drum Sequencer panel's pattern view (drum_seq_elements.cpp, kind "drumpattern").
void registerDrumSeqElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                         std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// DR.1: the Drum Sampler face's pad grid and role menu (drum_elements.cpp, kinds "drumpads", "drumrole").
void registerDrumElements(void (*reg)(std::string_view kind, std::string_view label, std::span<const StyleSpec> style,
                                      std::span<const std::string_view> slots, float w, float h, ElementFactory f));
// MX.3: a "scope" bound to several signals (doc::elementTraces) is a trace scope (trace_element.cpp); its style fields.
std::span<const StyleSpec> traceScopeStyle() noexcept;
std::unique_ptr<Element> makeTraceScope(const doc::PanelElement& desc);
// MX.12: the NEWEST sample of every signal of a trace tap — the trace scopes' shared window of it (trace_element.cpp
// TraceWindow: one read of the ring per feed update, whoever polls first), so a display beside the scopes costs no read
// of its own. `twin`: a trace scope's element (kind "scope", the tap's signals as its bindings) naming the tap.
// hold() in a paint (acquires the window), poll() per host poll (true: new frames), letGo() when no longer painted.
class TraceTail {
public:
  TraceTail();
  ~TraceTail();
  TraceTail(const TraceTail&) = delete;
  TraceTail& operator=(const TraceTail&) = delete;
  void attach(FaceHost* host) noexcept;                      // AQ.9: whom sound after silence wakes
  bool hold(PanelTarget& t, const doc::PanelElement& twin);  // false: no feed
  bool poll(PanelTarget& t, const doc::PanelElement& twin);
  void letGo();
  bool held() const noexcept;
  bool live() const noexcept;
  float newest(size_t slot) const noexcept;  // NaN: none
  // MX.20: the mean and RMS of slot's newest `frames` read (fewer when fewer are); false: none read.
  bool level(size_t slot, uint32_t frames, double& mean, double& rms) const noexcept;
  VoiceTapReader* reader(PanelTarget& t, const doc::PanelElement& twin) const;  // Element::voiceReader

private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
  uint64_t seen_ = 0;
};

// The curve editor (curve_element.cpp).
std::span<const StyleSpec> curveElementStyle() noexcept;
std::unique_ptr<Element> makeCurveElement(const doc::PanelElement& desc);

}  // namespace pq::views::panel
