#pragma once

// AQ.13: a PanelTarget that hands everything on to another one: what an embedded panel's target (embed_element.cpp) and
// the ghost pass's (group_panel_face.cpp) start from, each overriding only what it answers itself. They listed what they
// hand on by hand and missed functions added since (19 of 59 in the embed: no lane ticks, a Spread drag that set the
// knob, a Reset that said nothing plays). tests/views/test_forwarding_target.cpp reads the virtual functions out of
// element.h and depth_arcs.h: one that is not handed on here fails it.
// Not handed on: the selected group and the view values (PanelTarget's own, non-virtual: each target keeps its own).

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>

#include "pq/views/panel/element.h"
#include "pq/views/view_context.h"  // TextDraft

namespace pq::views::panel {

class ForwardingTarget : public PanelTarget {
public:
  explicit ForwardingTarget(PanelTarget& in) : in_(in) {}  // (not owned: outlives this one)

  const BoundInfo& info(const doc::Binding& b) const override { return in_.info(b); }
  double position(const doc::Binding& b) const override { return in_.position(b); }
  std::string format(const doc::Binding& b, double position) const override { return in_.format(b, position); }
  std::string formatValue(const doc::Binding& b, double value) const override { return in_.formatValue(b, value); }
  std::optional<double> parse(const doc::Binding& b, std::string_view text) const override { return in_.parse(b, text); }
  void begin(const doc::Binding& b, const char* label) override { in_.begin(b, label); }
  void setPosition(const doc::Binding& b, double position) override { in_.setPosition(b, position); }
  void setCurve(const doc::Binding& b, const dsp::Curve& c) override { in_.setCurve(b, c); }
  void end() override { in_.end(); }
  void cancel() override { in_.cancel(); }
  void setOnce(const doc::Binding& b, double position, const char* label) override { in_.setOnce(b, position, label); }
  void reset(const doc::Binding& b) override { in_.reset(b); }
  uint64_t revision() const override { return in_.revision(); }
  void notice(std::string_view message) override { in_.notice(message); }
  const TextDraft* textDraft(doc::DeviceId device) const override { return in_.textDraft(device); }
  void setTextDraft(doc::DeviceId device, TextDraft draft) override { in_.setTextDraft(device, std::move(draft)); }
  void bindingsChanged() override { in_.bindingsChanged(); }
  ui::Widget* menuHost() const noexcept override { return in_.menuHost(); }
  bool driven(const doc::Binding& b) const override { return in_.driven(b); }
  bool replaced(const doc::Binding& b) const override { return in_.replaced(b); }
  bool connect(const doc::Binding& from, const doc::Binding& to) override { return in_.connect(from, to); }
  bool resetState(const doc::Binding& b) override { return in_.resetState(b); }
  bool auditionKey(doc::DeviceId device, int32_t key, float velocity, float durationMs) override {
    return in_.auditionKey(device, key, velocity, durationMs);
  }
  void releaseAuditions() override { in_.releaseAuditions(); }
  VoiceTapReader* voices(const doc::Binding& b) override { return in_.voices(b); }
  doc::PanelPtr childPanel(const doc::Binding& b) const override { return in_.childPanel(b); }
  std::shared_ptr<MetaFace> engineFace(const doc::Binding& b, std::string_view typeId, FaceHost* host) override {
    return in_.engineFace(b, typeId, host);
  }
  devices::SpectrumFeed* signalFeed(const doc::Binding& b) override { return in_.signalFeed(b); }
  devices::SpectrumFeed* traceFeed(const doc::PanelElement& e) override { return in_.traceFeed(e); }
  const ui::ModulationRing* modulation(const doc::Binding& b) const override { return in_.modulation(b); }
  bool setModulation(const doc::Binding& b, const ui::ModulationRing& ring) override { return in_.setModulation(b, ring); }
  bool showPosition(const doc::Binding& b, std::optional<double> position) override { return in_.showPosition(b, position); }
  std::optional<double> shownPosition(const doc::Binding& b) const override { return in_.shownPosition(b); }
  std::optional<double> ghostPosition(const doc::Binding& b) const override { return in_.ghostPosition(b); }
  uint64_t modulationSerial() override { return in_.modulationSerial(); }
  void liveControl(const doc::Binding& b) override { in_.liveControl(b); }
  void liveStage(doc::DeviceId device) override { in_.liveStage(device); }
  bool modulationLive() const override { return in_.modulationLive(); }
  bool ghostPass() const noexcept override { return in_.ghostPass(); }
  double tempoBpm() const override { return in_.tempoBpm(); }
  bool transportPlaying() const override { return in_.transportPlaying(); }
  Ticks songTick() const override { return in_.songTick(); }
  double sampleRate() const override { return in_.sampleRate(); }
  double equaveCents() const override { return in_.equaveCents(); }
  bool run(const EditBuilder& build) override { return in_.run(build); }
  const doc::Project* project() const override { return in_.project(); }
  const doc::DeviceLibrary* deviceLibrary() const override { return in_.deviceLibrary(); }
  GroupResponses* responses() override { return in_.responses(); }
  bool hasVisualizer() const override { return in_.hasVisualizer(); }  // VS.11
  void openVisualizer(doc::DeviceId eq) override { in_.openVisualizer(eq); }
  std::optional<bool> foldOpen(uint32_t id) const override { return in_.foldOpen(id); }
  void setFoldOpen(uint32_t id, bool open) override { in_.setFoldOpen(id, open); }
  std::shared_ptr<const NoteStageStatus> noteStatus(doc::DeviceId device) const override { return in_.noteStatus(device); }
  std::shared_ptr<const dsp::ConvIrSummary> convolverIr(doc::DeviceId engine) const override { return in_.convolverIr(engine); }
  bool convolverIrSource() const override { return in_.convolverIrSource(); }
  std::string presetText(doc::DeviceId device) const override { return in_.presetText(device); }
  bool openPresets(doc::DeviceId device, ui::Vec2 at) override { return in_.openPresets(device, at); }
  bool pickSample(ui::Vec2 at, std::string label, SampleEditBuilder build) override {
    return in_.pickSample(at, std::move(label), std::move(build));
  }
  std::optional<bool> notePreview() const override { return in_.notePreview(); }
  void setNotePreview(bool on) override { in_.setNotePreview(on); }
  std::optional<uint32_t> laneShown() const override { return in_.laneShown(); }
  std::optional<uint32_t> laneChannelShown() const override { return in_.laneChannelShown(); }
  uint32_t laneCount(doc::DeviceId device) const override { return in_.laneCount(device); }
  uint32_t laneTicks(const doc::Binding& b, LaneTick* out, uint32_t cap) const override { return in_.laneTicks(b, out, cap); }
  std::optional<SpreadBand> spreadBand(const doc::Binding& b) const override { return in_.spreadBand(b); }
  bool spreadTool(const doc::Binding& b) const override { return in_.spreadTool(b); }
  void setSpread(const doc::Binding& b, double lo, double hi) override { in_.setSpread(b, lo, hi); }
  std::span<const DepthArc> depthArcs(const doc::Binding& b) const override { return in_.depthArcs(b); }
  // DepthGestures (MD.1).
  void beginDepth(doc::WireId wire) override { in_.beginDepth(wire); }
  void setDepth(doc::WireId wire, double depth) override { in_.setDepth(wire, depth); }
  void endDepth() override { in_.endDepth(); }
  void cancelDepth() override { in_.cancelDepth(); }
  void togglePolarity(doc::WireId wire) override { in_.togglePolarity(wire); }
  void resetDepth(doc::WireId wire) override { in_.resetDepth(wire); }
  std::string depthHelp(doc::WireId wire) const override { return in_.depthHelp(wire); }

protected:
  PanelTarget& in_;
};

}  // namespace pq::views::panel
