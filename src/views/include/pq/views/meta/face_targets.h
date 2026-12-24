#pragma once

// What faces bind to (TMM.4; pq/views/meta/meta_face.h):
//   DocTarget        one meta instance of the document, addressed by (device, name path; "" = a chain meta device
//                    itself): values from the snapshot (doc::metaParamValue), edits through doc::ops::setMetaParam in
//                    one store gesture per drag (one undo step; a drag never recompiles: params are runtime values)
//   SyntheticVoices  a VoiceTapReader that plays voices from a list (goldens, tests, benchmarks): fixed phases, or
//                    phases advanced by advance(seconds) at each voice's frequency with 8 sampled phases per 64-frame
//                    block at 48 kHz (what TMM.2's tap records). TMM.2's real reader replaces it in the app.
//
// UI thread only.

#include <cstdint>
#include <optional>
#include <utility>
#include <span>
#include <string>
#include <vector>

#include "pq/document/model.h"
#include "pq/views/meta/meta_face.h"
#include "pq/views/modulation_scope.h"

namespace pq::views {

class ViewContext;

class DocTarget final : public MetaTarget {
public:
  DocTarget(ViewContext& ctx, doc::DeviceId device, std::string path, const meta::Type& type)
      : ctx_(ctx), device_(device), path_(std::move(path)), type_(type) {}
  ~DocTarget() override;
  double value(size_t param) const override;
  bool editable() const noexcept override;
  void begin(const char* label) override;
  void set(size_t param, double value) override;
  void end() override;
  void cancel() override;
  void reset(size_t param) override;
  // TMM.7: settings (one step each), data (doc::ops::setMetaData: inside a drag's gesture, else its own step), the
  // status line.
  double setting(size_t i) const override;
  void setSetting(size_t i, double value) override;
  meta::DataPtr data() const override;
  void setData(meta::DataPtr data) override;
  void notice(std::string_view message) override;
  const meta::Type* targetType() const noexcept override { return &type_; }
  // TX.spectrogram: the degrees of the effective tuning of the track holding the device (doc::effectiveTuning).
  void pitchGuides(float loHz, float hiHz, std::vector<PitchGuide>& out) const override;
  uint64_t guidesKey() const override;
  std::string pitchName(const PitchGuide& g) const override;  // SM.11: the piano roll's row label + equave
  bool sliceSample(int by, double amount) override;            // SM.12
  bool sliceToNotes() override;
  TonePort* tonePort() const override;  // VZ.3: the context's (ViewContext::tonePort)
  Library* userLibrary() const override;  // WT.7: the context's (ViewContext::library)
  const media::WaveformOverview* sampleOverview(uint32_t sample) const override;  // SM.10: ViewContext::waveforms
  bool sampleMissing(uint32_t sample) const override;                             // SW.U4
  uint64_t overviewRevision() const override;
  const media::SampleWindow* sampleWindow(uint32_t sample, int64_t frame0, int64_t frame1) const override;  // WF.1
  const dsp::Curve* curve(size_t param) const override;  // GU.1: a chain meta device's own (path ""); nested: null
  bool showPosition(size_t param, std::optional<double> position) override;  // TL.6
  // bug-mod-ghost: the instance's params as live modulation has them (ViewContext::liveModulation; a chain meta device
  // itself, path "": a nested call's params are not wire targets).
  std::optional<double> ghostPosition(size_t param) const override;
  bool modulated(size_t param) const override;
  uint64_t modulationSerial() override;
  bool modulationLive() const override;
  void liveParam(size_t param) override;  // CP.13a
  // MD.2: the focused cables' depth arcs on a chain meta device's params (path ""), their gestures (DepthEditor).
  std::span<const DepthArc> depthArcs(size_t param) const override;
  void beginDepth(doc::WireId) override { depth_.begin(); }
  void setDepth(doc::WireId wire, double depth) override { depth_.set(wire, depth); }
  void endDepth() override { depth_.end(); }
  void cancelDepth() override { depth_.cancel(); }
  void togglePolarity(doc::WireId wire) override { depth_.togglePolarity(wire); }
  void resetDepth(doc::WireId wire) override { depth_.reset(wire); }
  std::string depthHelp(doc::WireId wire) const override { return depth_.help(wire); }
  doc::DeviceId device() const noexcept { return device_; }
  const std::string& path() const noexcept { return path_; }

private:
  // TMM.13-fix2 (MM review H5): the instance's device in the current document, found once per snapshot (a face reads
  // its values several times per paint; doc::findDevice walks the whole project each time). The snapshot is held, so a
  // later one at the same address can never be mistaken for it.
  const doc::Device* dev() const;

  ViewContext& ctx_;
  doc::DeviceId device_;
  std::string path_;
  const meta::Type& type_;
  bool gesture_ = false;
  mutable doc::Snapshot seen_;
  mutable const doc::Device* seenDevice_ = nullptr;
  // SW.P2: value(i) of seen_ (its curve evaluated once per snapshot, not per read: a face reads each several times a
  // paint); NaN: not read yet. Cleared with seen_.
  mutable std::vector<double> values_;
  std::vector<std::pair<size_t, double>> shown_;  // TL.6: positions shown instead of the stored ones (by param)
  ModulationScope modScope_;                       // AQ.6: the modulated controls of the device (modulationSerial)
  DepthEditor depth_{ctx_};                        // MD.2
  mutable std::vector<DepthArc> arcs_;             // MD.2: depthArcs' answer
};

// TMM.10 / TX.panel-faces: the meta type of the instance at name path `path` of device `device` ("" = a chain meta
// device itself; else a meta call in its circuit, in its stored state or found in the patch it plays), or null. What a
// panel's engine element shows (the document panel target's engineFace, the project patch view's faces).
const meta::Type* metaTypeAt(const ViewContext& ctx, doc::DeviceId device, std::string_view path);

class SyntheticVoices final : public VoiceTapReader {
public:
  struct Voice {
    uint32_t slot = 0;
    double hz = 0.0;     // phase increment per second (0: fixed)
    double phase = 0.0;  // the current phase, 0..1
    double position = 0.0;  // TMM.7: the position reported with it (a wavetable's frame position)
    double increment = 0.0; // TMM.17: the increment reported with it (cycles per sample; kept by freeze())
  };
  void setVoices(std::vector<Voice> v);
  // TMM.17: the rate FaceVoice::rate reports (samples per second the increments are per; 0, the default: unknown).
  void setRate(double rate) noexcept { rate_ = rate; }
  const std::vector<Voice>& voicesNow() const noexcept { return voices_; }
  // Moves every voice on by `seconds` (records 8 phases per 64-frame block at 48 kHz, as the tap would).
  void advance(double seconds);
  // Stops every voice where it is (hz = 0), keeping the phases sampled so far for the next read (a still frame:
  // goldens).
  void freeze();
  uint32_t read(std::span<FaceVoice> out) override;
  // SM.13: fixed grains reported as live (a still frame of a granulator: goldens, tests).
  void setGrains(std::vector<FaceGrain> g) {
    grains_ = std::move(g);
    ++serial_;
  }
  uint32_t grains(std::span<FaceGrain> out) const override;
  uint64_t serial() const noexcept override { return serial_; }
  // Live (the host keeps polling) while a voice moves (hz != 0): fixed voices are read once and stay shown.
  bool live() const noexcept override;

private:
  std::vector<Voice> voices_;
  std::vector<std::vector<float>> pending_;  // per voice: the phases sampled since the last read
  std::vector<FaceGrain> grains_;
  uint64_t serial_ = 1;
  double rate_ = 0.0;
};

}  // namespace pq::views
