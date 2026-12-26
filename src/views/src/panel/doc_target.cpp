// GU.3: the document's PanelTarget (pq/views/panel/group_panel_face.h makeDocPanelTarget): what a group panel's
// bindings resolve to and how its elements edit them.
//
//   resolve   once per snapshot the group's track's blocks are indexed by id (one walk of one list; every binding of the
//             panel is inside the group, so in that list); a binding's BoundInfo is cached per binding and redone in
//             place when the snapshot changed (references stay valid); signatures are cached per patch.
//   control   a param of a block (its patch's ParamInfo: label, steps, bool; the device's own curve else the declared
//             one), or of a nested meta module (meta path: the type's ParamSpec and declared curve). Positions are what
//             the document stores (GU.1). A drag is one store gesture of param writes (one undo step, no compile).
//   setting   an instrument group's polyphony (doc::groupSettings), a patch's `real const` input, a meta module's
//             setting. Inside a gesture its positions are a preview; end() commits it once (one Structural step: one
//             recompile). A DATA KNOB (CV.2: a Setting binding naming a field of an engine's data record) is not a
//             preview (SI.2): begin() opens the store gesture and every position is a data write inside it — heard
//             while dragged, one undo step, never a compile.
//   curve     ops::setParamCurve inside the gesture (no compile within the curve's class).
//   macro     (GU.13, the old device panel's T4.8) a control a rack's macro drives (a Travel wire from the macro's value
//             block) shows where the macro puts it and, edited, turns the macro (the inverse of the mapping); the mapped
//             controls are found in the context's one table (ViewContext::macroMapping), whatever number of panels asks.
//   shown     (GU.13) the host's per-control overrides: a live modulation ring, a position shown instead of the stored
//             one (an automated control at the playhead).
//   strokes   a painted EQ band's controls show what its strokes do at the playhead (shown, above; what they are where the band
//             does the most, edit_modules.h strokesPosition, while no host shows a position) and stand for all of them: turned,
//             the lane turns as a whole, from where it was taken hold of. A param write would switch the lane off, and every
//             stroke with it. Once it is off (overridden), they are knobs like any other.
//   ghost     (bug-mod-ghost) where live modulation has a control now (ViewContext::liveModulation: the tap of its param
//             through its curve), for every host the panel is drawn in; the responses' driven controls read it.

#include <cctype>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "pq/document/devices.h"
#include "pq/document/edit_devices.h"
#include "pq/document/edit_lanes.h"
#include "pq/document/edit_meta.h"
#include "pq/document/edit_modules.h"
#include "pq/document/edit_panels.h"
#include "pq/document/modules.h"
#include "pq/document/modules_eq.h"
#include "pq/document/lanes.h"
#include "pq/document/main_path.h"
#include "pq/document/meta.h"
#include "pq/document/note_devices.h"
#include "pq/document/note_pattern.h"
#include "pq/meta/registry.h"
#include "pq/views/devices/device_model.h"
#include "pq/views/live_modulation.h"
#include "pq/document/panel.h"
#include "pq/document/pitch_resolve.h"
#include "pq/document/plugin_devices.h"
#include "pq/document/racks.h"
#include "pq/views/meta/face_targets.h"
#include "pq/ui/controls.h"
#include "pq/views/panel/group_panel_face.h"
#include "pq/views/panel/group_responses.h"
#include "pq/views/browser/preset_menu.h"
#include "pq/views/browser/sample_picker.h"
#include "pq/views/depth_arcs.h"
#include "pq/views/sample_drop.h"
#include "pq/views/view_context.h"
#include "pq/views/visualizer.h"

namespace pq::views::panel {

namespace {

// A value in a curve's units as text (for bindings without a patch ParamInfo: meta params, settings).
std::string formatUnits(const dsp::Curve& c, double v) { return formatCurveUnits(c, v); }

// AP.6: a note device's structural setting `name` as its type declares it (range, step, a switch); null: not one.
const doc::NoteParamSpec* noteSetting(const doc::Device& d, std::string_view name) {
  const doc::NoteDeviceType* t = doc::noteDeviceTypeOf(d);
  const doc::NoteParamSpec* s = t != nullptr ? t->param(name) : nullptr;
  return s != nullptr && !s->runtime ? s : nullptr;
}

dsp::Curve linearOver(double min, double max, double step) {
  dsp::Curve c = dsp::curvePreset(dsp::CurvePreset::Linear, min, max);
  c.step = step;
  return c;
}

double settingValue(const dsp::Curve& c, double position) noexcept { return dsp::evalCurve(c, std::clamp(position, 0.0, 1.0)); }

// GU.7: the display state of an analyser shown on a signal (no engine block holds it): the type's defaults, edited in
// place (not saved, not undoable).
class LocalTarget final : public MetaTarget {
public:
  explicit LocalTarget(const meta::Type& t) : type_(&t), data_(t.defaultData ? t.defaultData() : nullptr) {}
  const meta::Type* targetType() const noexcept override { return type_; }
  double value(size_t param) const override { return param < type_->params.size() ? type_->params[param].def : 0.0; }
  void begin(const char*) override {}
  void set(size_t, double) override {}
  void end() override {}
  void cancel() override {}
  void reset(size_t) override {}
  meta::DataPtr data() const override { return data_; }
  void setData(meta::DataPtr d) override {
    if (d) data_ = std::move(d);
  }

private:
  const meta::Type* type_;
  meta::DataPtr data_;
};

class DocPanelTarget final : public PanelTarget {
public:
  DocPanelTarget(ViewContext& ctx, doc::DeviceId group, std::function<ui::Widget*()> host)
      : ctx_(ctx), group_(group), host_(std::move(host)) {}
  ~DocPanelTarget() override {
    cancel();
    if (usedResponses_) ctx_.groupResponses().releasePositions(this);
  }

  const BoundInfo& info(const doc::Binding& b) const override { return resolved(b).info; }

  // SM.9: the group's fold sections, in the store's view state (saved, not undoable).
  std::optional<bool> foldOpen(uint32_t id) const override {
    const auto& all = ctx_.store().view().panelWindows;
    const auto it = all.find(group_.value);
    return it == all.end() ? std::nullopt : it->second.foldOpen(id);
  }
  std::shared_ptr<const NoteStageStatus> noteStatus(doc::DeviceId device) const override {  // AP.6
    return ctx_.noteStageStatus(device);
  }
  std::shared_ptr<const dsp::ConvIrSummary> convolverIr(doc::DeviceId engine) const override {  // CV.2
    return ctx_.convolverIr(engine);
  }
  bool convolverIrSource() const override { return ctx_.hasConvolverIrSource(); }
  std::string presetText(doc::DeviceId device) const override { return presetSlotText(ctx_, device); }  // PS.1
  bool openPresets(doc::DeviceId device, ui::Vec2 at) override {
    ui::Widget* host = host_ ? host_() : nullptr;
    return host != nullptr && openPresetMenu(ctx_, *host, at, device) != nullptr;
  }
  bool pickSample(ui::Vec2 at, std::string label, SampleEditBuilder build) override {  // CV.2
    ui::Widget* host = host_ ? host_() : nullptr;
    if (host == nullptr) return false;
    SamplePickerOptions o;
    ViewContext& ctx = ctx_;  // (lives longer than any picker: the callback holds no target)
    o.chooseText = label;  // BR.X: the help text's "Enter chooses it (Set Convolution IR)"
    o.onChoose = [&ctx, label = std::move(label), build = std::move(build)](const std::string& path) {
      (void)views::withSampleFile(ctx, path, label, build);
    };
    return openSamplePicker(*host, at, ctx_, std::move(o)) != nullptr;
  }
  std::optional<bool> notePreview() const override { return ctx_.notePreview(); }  // AP.7
  void setNotePreview(bool on) override { ctx_.setNotePreview(on); }
  void setFoldOpen(uint32_t id, bool open) override {
    doc::PanelWindowView& v = ctx_.store().view().panelWindows[group_.value];
    if (v.foldOpen(id) == open) return;
    v.setFoldOpen(id, open);
    ctx_.panelFoldsChanged();
  }

  double position(const doc::Binding& b) const override {
    for (const Pending& p : pending_)
      if (p.b == b) return p.position;
    for (const Grip& g : grips_)  // (under the hand while the song goes on)
      if (g.b == b) return g.now;
    if (const std::optional<double> s = shownPosition(b)) return *s;
    const Resolved& r = resolved(b);
    if (const std::optional<double> s = strokes(b, r)) return *s;
    if (!r.info.valid || r.device == nullptr) return 0.0;
    const doc::Device& d = *r.device;
    switch (r.how) {
      case How::Param:
        // FD.11 / FD.12: on a lane's page the lane's own position (All + its spread + its offset, clamped: lanes.h
        // "Lane tabs").
        if (lane_ && lanes(b, d)) return doc::lanePosition(d, *lane_, devices::storedPosition(r.param, d), spreadLanes(d));
        if (const std::optional<Mapped> m = mapped(b)) return std::clamp(m->min + (m->max - m->min) * played(m->block, 0), 0.0, 1.0);
        return devices::storedPosition(r.param, d);
      case How::MetaParam:  // SW.P2: of the device object it was resolved from (immutable: a new value is a new object)
        if (!r.metaPosValid) r.metaPos = doc::metaParamPosition(d, b.meta, *r.type, r.index), r.metaPosValid = true;
        return r.metaPos;
      case How::Active: return d.active ? 1.0 : 0.0;
      case How::GroupMix: {  // BR22.B: 100 % without a Mix block
        const doc::Device* mix = groupMix();
        const doc::DeviceValue* v = mix != nullptr ? mix->param(doc::kValueParam) : nullptr;
        return v != nullptr ? v->value : 1.0;
      }
      case How::MetaData: {  // CV.2: a data knob: the record's field (absent: the field's default)
        // SL.5: on a lane's page the lane's own position (lanes.h "Lane data": All + its spread + its offset).
        if (const std::optional<LaneControl> lc = lane_ ? laneControl(b, r) : std::nullopt)
          return doc::lanePosition(lc->values, lc->base, *lane_, lc->all, spreadLanes(*lc, b.device));
        return dataPosition(b, r);
      }
      case How::GroupSetting:
      case How::Const:
      case How::MetaSetting: {
        double v = r.def;
        if (r.how == How::MetaSetting && !b.meta.empty()) {
          if (const doc::MetaInstance* m = d.metaAt(b.meta))
            if (const doc::DeviceValue* x = m->setting(b.name)) v = x->value;
        } else if (const doc::DeviceValue* x = d.setting(b.name)) {
          v = x->value;
        }
        return dsp::curvePosition(r.info.curve, v, 0.0);
      }
      case How::None: break;
    }
    return 0.0;
  }

  // MX.21: a value the DSP reads (a cable's live value replacing a normal), in the control's units and format.
  std::string formatValue(const doc::Binding& b, double value) const override {
    const Resolved& r = resolved(b);
    if (!r.info.valid || !std::isfinite(value)) return "—";
    if (r.how == How::Param) {
      devices::ParamInfo pi = r.param;
      pi.curve = r.info.curve;
      if (pi.unit == devices::DisplayUnit::None && r.info.curve.unit != dsp::CurveUnit::None && !pi.isBool)
        return formatUnits(r.info.curve, dsp::curveInput(r.info.curve, value));
      return devices::formatValue(pi, value);
    }
    std::string s = formatUnits(r.info.curve, dsp::curveInput(r.info.curve, value));
    if (!r.unit.empty()) s += " " + r.unit;
    return s;
  }
  std::string format(const doc::Binding& b, double position) const override {
    const Resolved& r = resolved(b);
    if (!r.info.valid) return "—";
    const double p = std::clamp(position, 0.0, 1.0);
    if (r.how == How::Param) {
      devices::ParamInfo pi = r.param;
      pi.curve = r.info.curve;
      // A curve that names its own unit (a value block's curve set to Hz, %) reads in it; else the param's display.
      if (pi.unit == devices::DisplayUnit::None && r.info.curve.unit != dsp::CurveUnit::None && !pi.isBool)
        return formatUnits(r.info.curve, dsp::evalCurveUnits(r.info.curve, p));
      return devices::formatValue(pi, devices::fromPosition(pi, p));
    }
    const double v = r.how == How::MetaParam ? dsp::evalCurveUnits(r.info.curve, p) : settingValue(r.info.curve, p);
    if (!r.info.choices.empty()) {
      const size_t i = static_cast<size_t>(std::clamp<long>(std::lround(v - r.info.curve.min), 0, static_cast<long>(r.info.choices.size()) - 1));
      return r.info.choices[i];
    }
    if (r.info.isSwitch) return v >= 0.5 ? "On" : "Off";
    if (!r.maxLabel.empty() && v >= r.info.curve.max - 1e-9 * std::fabs(r.info.curve.max)) return r.maxLabel;  // BR.X
    std::string s = formatUnits(r.info.curve, v);
    if (!r.unit.empty()) s += " " + r.unit;
    return s;
  }

  std::optional<double> parse(const doc::Binding& b, std::string_view text) const override {
    const Resolved& r = resolved(b);
    if (!r.info.valid) return std::nullopt;
    const double hint = position(b);
    if (r.how == How::Param && r.info.curve.min == r.param.declared.min && r.info.curve.max == r.param.declared.max &&
        r.info.curve.unit == r.param.declared.unit) {  // the declared range and unit: the param's own reader
      devices::ParamInfo pi = r.param;
      pi.curve = r.info.curve;
      const std::optional<double> v = devices::parseValue(pi, text, devices::fromPosition(pi, hint));
      if (!v) return std::nullopt;
      return devices::toPosition(pi, *v, hint);
    }
    for (size_t i = 0; i < r.info.choices.size(); ++i)
      if (r.info.choices[i] == text) return dsp::curvePosition(r.info.curve, r.info.curve.min + static_cast<double>(i), hint);
    if (!r.maxLabel.empty() && text.size() == r.maxLabel.size() &&  // BR.X: the top's word, any case
        std::equal(text.begin(), text.end(), r.maxLabel.begin(), [](char a, char c) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(c)); }))
      return 1.0;
    // A number in the unit the control shows, or with its own.
    const double now = r.how == How::Param || r.how == How::MetaParam ? dsp::evalCurveUnits(r.info.curve, hint) : settingValue(r.info.curve, hint);
    std::optional<double> v = parseCurveUnits(r.info.curve, text, now, r.unit);
    if (!v && r.info.curve.unit == dsp::CurveUnit::Db && (ui::sameUnit(text, "-inf") || ui::sameUnit(text, "-inf dB"))) v = r.info.curve.min;
    if (!v) return std::nullopt;
    // (a value in the curve's own units: a dB curve's output conversion applies after it)
    return dsp::curvePosition(r.info.curve, dsp::curveOutput(r.info.curve, *v), hint);
  }

  void begin(const doc::Binding& b, const char* label) override {
    const Resolved& r = resolved(b);
    if (!r.info.valid) return;
    inGesture_ = true;
    // A setting: a preview until end() — but SI.2: a DATA KNOB is written (and heard) while it is dragged, inside the
    // store gesture (a data write never recompiles; the link's prep job is latest-wins).
    if (r.info.setting && r.how != How::MetaData) return;
    if (!storeGesture_ && !ctx_.store().inGesture()) storeGesture_ = ctx_.store().beginGesture(said(label, r)).ok();
    if (!strokesFrom_) {
      held_ = shown_;
      strokesFrom_ = ctx_.doc();  // (after it: a gesture first brings in the strokes that are still being worked out)
    }
  }

  void setPosition(const doc::Binding& b, double position) override {
    const Resolved& r = resolved(b);
    if (!r.info.valid) return;
    position = std::clamp(position, 0.0, 1.0);
    if (r.info.setting) {
      if (!inGesture_) {
        setOnce(b, position, "Panel Setting");
        return;
      }
      if (r.how == How::MetaData && ctx_.store().inGesture()) {  // SI.2: a data knob follows the drag (one undo step)
        dispatch(settingEdit(b, r, position));
        return;
      }
      for (Pending& p : pending_)
        if (p.b == b) {
          p.position = position;
          return;
        }
      pending_.push_back({b, position});
      return;
    }
    if (strokesFrom_ && strokes(b, r)) return drag(b, r, position);
    dispatch(paramEdit(b, r, position));
    if (r.how == How::GroupMix) mixDrag_ = true;
  }

  void setCurve(const doc::Binding& b, const dsp::Curve& c) override {
    const Resolved& r = resolved(b);
    const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
    if (!r.info.valid || r.how != How::Param || lib == nullptr) {
      notice("Only a block's control has a curve here");
      return;
    }
    dispatch(doc::ops::setParamCurve(*ctx_.doc(), *lib, b.device, b.name, c));
  }

  void end() override {
    inGesture_ = false;
    letGo();
    if (!pending_.empty()) {
      // The settings previewed: one step (inside the store gesture when controls joined it).
      doc::Batch batch{"Panel Setting", {}};
      for (const Pending& p : pending_) {
        const Resolved& r = resolved(p.b);
        if (r.info.valid)
          if (doc::ops::EditResult e = settingEdit(p.b, r, p.position); e && !e->empty()) batch.commands.push_back(e->command);
      }
      pending_.clear();
      if (!batch.commands.empty()) {
        if (Status s = ctx_.store().dispatch(batch.commands.size() == 1 ? batch.commands.front() : doc::Command(std::move(batch))); !s)
          notice(s.error().message);
      }
    }
    if (storeGesture_) {
      storeGesture_ = false;
      // BR22.B: a group's offered Mix dragged down and back to 100 %: no block is made.
      const doc::Device* mix = mixDrag_ ? groupMix() : nullptr;
      if (ctx_.store().inGesture()) (void)(mix != nullptr && doc::groupMixFull(*mix) ? ctx_.store().cancelGesture() : ctx_.store().commitGesture());
    }
    mixDrag_ = false;
  }

  void cancel() override {
    inGesture_ = false;
    letGo();
    mixDrag_ = false;
    pending_.clear();
    if (storeGesture_) {
      storeGesture_ = false;
      if (ctx_.store().inGesture()) (void)ctx_.store().cancelGesture();
    }
  }

  void setOnce(const doc::Binding& b, double position, const char* label) override {
    const Resolved& r = resolved(b);
    if (!r.info.valid) return;
    position = std::clamp(position, 0.0, 1.0);
    if (r.info.setting) return dispatch(settingEdit(b, r, position));
    const doc::ops::EditResult e = paramEdit(b, r, position);
    if (!e || e->empty() || (e->batch().label != "Device Parameter" && e->batch().label != "Painted Strokes")) return dispatch(e);  // (an op that has its own words)
    doc::Batch named = e->batch();
    named.label = said(label, r);
    if (Status s = ctx_.store().dispatch(doc::Command(std::move(named))); !s) notice(s.error().message);
  }

  void reset(const doc::Binding& b) override {
    const Resolved& r = resolved(b);
    if (!r.info.valid) return;
    const doc::Project& p = *ctx_.doc();
    if (strokes(b, r)) return notice("Painted band: its strokes have no default to go back to. Delete removes the band with all of them.");
    switch (r.how) {
      case How::Param:
        if (lane_ && lanes(b, *r.device)) {  // FD.11: the lane's offset goes: it is All again
          dispatch(doc::ops::setLaneParam(p, b.device, *lane_, std::nullopt));
          break;
        }
        // VP.7: a plugin's param keeps a value at its default (its knob stays: removing the value would un-expose it;
        // the "+" picker does that).
        if (r.device != nullptr && doc::isPluginDevice(*r.device) && r.device->plugin)
          if (const std::optional<uint32_t> id = doc::pluginParamId(b.name))
            if (const doc::PluginParamRef* pr = r.device->plugin->param(*id)) {
              dispatch(doc::ops::setDeviceParam(p, b.device, b.name, std::clamp(pr->defaultValue, 0.0, 1.0)));
              break;
            }
        dispatch(doc::ops::setDeviceParam(p, b.device, b.name, std::nullopt));
        break;
      case How::MetaParam: dispatch(doc::ops::setMetaParam(p, b.device, b.meta, r.type->id, b.name, std::nullopt)); break;
      case How::GroupSetting:
      case How::Const: dispatch(doc::ops::setDeviceSetting(p, b.device, b.name, std::nullopt)); break;
      case How::MetaSetting: dispatch(doc::ops::setMetaSetting(p, b.device, b.meta, r.type->id, b.name, std::nullopt)); break;
      case How::MetaData:
        if (lane_ && laneControl(b, r)) {  // SL.5: the lane's offset goes: it is All again
          dispatch(doc::ops::setMetaLaneField(p, b.device, b.name, *lane_, std::nullopt));
          break;
        }
        dispatch(settingEdit(b, r, dsp::curvePosition(r.info.curve, r.def, 0.0)));  // CV.2
        break;
      case How::Active: {
        const doc::DeviceId one[] = {b.device};
        dispatch(doc::ops::setDevicesActive(p, one, true));
        break;
      }
      case How::GroupMix: dispatch(doc::ops::setGroupMix(p, ctx_.store().ids(), b.device, 1.0)); break;
      case How::None: break;
    }
  }

  void bindingsChanged() override {
    cache_.clear();
    lastKey_ = nullptr, lastEntry_ = nullptr;
  }  // (keyed by the elements' binding addresses)
  bool replaced(const doc::Binding& b) const override {
    const doc::Snapshot& s = ctx_.doc();
    if (!s || b.kind != doc::BindingKind::Control || !b.meta.empty() || b.name != doc::kValueParam) return false;
    const doc::WireList* wl = &doc::wiresOf(*s);
    if (const uint64_t ends = ctx_.wireEnds(); ends != replacedOf_) {  // once per set of cables: the value blocks whose
      replacedOf_ = ends;                                              // every outgoing wire is a replaced normal
      replaced_.clear();
      std::unordered_map<uint32_t, bool> all;  // block → every wire out of it a replaced normal (so far)
      for (const doc::Wire& w : *wl) {
        if (w.fromNoteSource() || w.fromMixerOut() || !w.from.valid()) continue;
        auto [it, fresh] = all.try_emplace(w.from.value, true);
        it->second = it->second && w.normal && doc::normalOverridden(*s, w);
      }
      for (const auto& [id, yes] : all)
        if (yes) replaced_.push_back(id);
      std::sort(replaced_.begin(), replaced_.end());
    }
    return std::binary_search(replaced_.begin(), replaced_.end(), b.device.value);
  }
  // MD.1 (pq/views/depth_arcs.h): the focused cables' arcs on a control; their gestures through the store.
  std::span<const DepthArc> depthArcs(const doc::Binding& b) const override {
    arcs_.clear();
    const doc::Snapshot& s = ctx_.doc();
    if (!s || b.kind != doc::BindingKind::Control || !b.meta.empty() || ghostPass()) return {};  // MD.3: no focus needed
    if (ctx_.depthWires().into(*s, b.device).empty()) return {};  // MD.4: the index first (no position read)
    views::depthArcs(*s, ctx_.depthWires(), ctx_.modulationFocus(), b.device, b.name, std::clamp(position(b), 0.0, 1.0), arcs_,
                     ctx_.lastDepthWire(), &info(b).curve);
    // MD.5: a stepped control's arcs on the steps it switches over, for every drawer (MD.4 snapped only the panel's
    // generic rings: a stepped knob's own arcs ran between its steps).
    if (!arcs_.empty()) snapDepthArcs(arcs_, info(b).steps);
    // FX.1c: the panel's own module modulating its control (a cable from inside this group: the Auto Filter's LFO / Env
    // sum into its Frequency) keeps its arc innermost, whatever was touched last — the cables plugged in from outside
    // stay where they are drawn, so a drag on one ring never moves another under the pointer.
    if (arcs_.size() > 1) {
      auto inside = [&](const DepthArc& a) {
        const doc::Wire* w = doc::findWire(*s, a.wire);
        if (w == nullptr) return false;
        for (doc::DeviceId at = w->from; at.valid();) {
          if (at == group_) return true;
          const doc::Device* d = device(at);
          if (d == nullptr) return false;
          at = d->group;
        }
        return false;
      };
      std::stable_partition(arcs_.begin(), arcs_.end(), inside);
    }
    return arcs_;
  }
  void beginDepth(doc::WireId) override { depth_.begin(); }
  void setDepth(doc::WireId wire, double depth) override { depth_.set(wire, depth); }
  void endDepth() override { depth_.end(); }
  void cancelDepth() override { depth_.cancel(); }
  void togglePolarity(doc::WireId wire) override { depth_.togglePolarity(wire); }
  void resetDepth(doc::WireId wire) override { depth_.reset(wire); }
  std::string depthHelp(doc::WireId wire) const override { return depth_.help(wire); }
  const ui::ModulationRing* modulation(const doc::Binding& b) const override {
    for (const auto& [k, r] : rings_)
      if (k == b) return &r;
    return nullptr;
  }
  bool setModulation(const doc::Binding& b, const ui::ModulationRing& ring) override {
    for (auto it = rings_.begin(); it != rings_.end(); ++it)
      if (it->first == b) {
        if (it->second == ring) return false;
        if (ring.active) it->second = ring;
        else rings_.erase(it);
        return true;
      }
    if (!ring.active) return false;
    rings_.emplace_back(b, ring);
    return true;
  }
  bool transportPlaying() const override { return ctx_.playing(); }
  Ticks songTick() const override { return ctx_.liveClipAt(); }  // DR.4
  double sampleRate() const override { return ctx_.sampleRate(); }
  double equaveCents() const override {  // BR.AA: the panel's track's effective tuning
    const doc::Snapshot& d = ctx_.doc();
    if (!d) return 1200.0;
    const doc::DeviceLoc l = doc::findDevice(*d, group_);
    const std::optional<doc::TrackPath> path = l.track != nullptr ? doc::findTrack(*d, l.track->id) : std::nullopt;
    const doc::TuningDef* def = path ? doc::effectiveTuningRef(*d, *path).def : nullptr;
    if (def == nullptr) return 1200.0;
    if (const tuning::Edo* e = def->edo()) return e->equaveCents();
    if (const tuning::MosParams* m = def->mos()) return m->period;
    if (const Result<tuning::Tuning> t = doc::buildTuning(*def); t.ok())
      if (const tuning::Scale* sc = t->scale()) return sc->equaveCents();
    return 1200.0;
  }
  double tempoBpm() const override {
    const doc::Snapshot& d = ctx_.doc();
    return d && d->timeline ? d->timeline->tempoMap.bpmAt(ctx_.liveClipAt()) : 120.0;
  }
  bool showPosition(const doc::Binding& b, std::optional<double> position) override {
    // TL.6: a native engine's face shows it too (its controls read the engine's DocTarget, not this target).
    bool engine = false;
    for (const Engine& e : engines_)
      if (e.device == b.device && e.meta == b.meta)
        if (const int32_t i = e.face->type().paramIndex(b.name); i >= 0)
          engine = e.face->target().showPosition(static_cast<size_t>(i), position) || engine;
    for (auto it = shown_.begin(); it != shown_.end(); ++it)
      if (it->first == b) {
        if (position && it->second == *position) return engine;
        if (position) it->second = *position;
        else shown_.erase(it);
        return true;
      }
    if (!position) return engine;
    shown_.emplace_back(b, *position);
    return true;
  }
  std::optional<double> shownPosition(const doc::Binding& b) const override {
    for (const auto& [k, v] : shown_)
      if (k == b) return v;
    return std::nullopt;
  }
  uint64_t revision() const override {
    sync();
    return rev_;
  }
  void notice(std::string_view message) override { ctx_.setStatus(std::string(message)); }
  const TextDraft* textDraft(doc::DeviceId device) const override { return ctx_.textDraft(device); }  // BR22.L
  void setTextDraft(doc::DeviceId device, TextDraft draft) override { ctx_.setTextDraft(device, std::move(draft)); }
  bool resetState(const doc::Binding& b) override { return b.device.valid() && ctx_.transport().resetDeviceState(b.device.value); }  // MX.19
  bool auditionKey(doc::DeviceId device, int32_t key, float velocity, float durationMs) override {  // DR.1
    if (!device.valid()) return false;
    ctx_.transport().auditionKey(device.value, key, velocity, durationMs);
    return true;
  }
  void releaseAuditions() override { ctx_.transport().releaseAuditions(); }
  // GU.6: a child group's panel (the group's track's list, indexed once per snapshot).
  doc::PanelPtr childPanel(const doc::Binding& b) const override {
    sync();
    const doc::Device* d = device(b.device);
    return d != nullptr && doc::isGroupDevice(*d) && d->hasPanel() ? d->panel : nullptr;
  }
  ui::Widget* menuHost() const noexcept override { return host_ ? host_() : nullptr; }

  // GU.7: voices of a Signal binding (the lowering's voice tap while a display shows it), of a Data binding (the
  // engine's own: the Wavetable's frame-table tap, the Envelope's voice tap).
  VoiceTapReader* voices(const doc::Binding& b) override {
    if (b.kind == doc::BindingKind::Signal) return ctx_.faceVoices(b.device, doc::tapPath(doc::ElementTap::Voice, b.name));
    if (b.kind == doc::BindingKind::Data) return ctx_.faceVoices(b.device, b.meta);
    return nullptr;
  }
  devices::SpectrumFeed* signalFeed(const doc::Binding& b) override {
    if (b.kind == doc::BindingKind::Signal) return ctx_.analysisFeed(b.device, doc::tapPath(doc::ElementTap::Signal, b.name));
    if (b.kind == doc::BindingKind::Data && b.meta.empty()) return ctx_.analysisFeed(b.device);
    return nullptr;
  }
  devices::SpectrumFeed* traceFeed(const doc::PanelElement& e) override {
    const doc::Binding* b = e.binding(0);
    if (b == nullptr || b->kind != doc::BindingKind::Signal) return nullptr;
    const std::string path = doc::traceTapPath(e);
    return path.empty() ? nullptr : ctx_.analysisFeed(b->device, path);
  }
  std::shared_ptr<MetaFace> engineFace(const doc::Binding& b, std::string_view typeId, FaceHost* host) override {
    // AQ.9: the host the faces wake is the target's, not the one a face was made with: a panel makes its elements before
    // it has a host (its constructor), and the faces are shared — made then, they woke nobody.
    if (host != nullptr) faceHost_ = host;
    const bool signal = b.kind == doc::BindingKind::Signal;
    if (!signal && b.kind != doc::BindingKind::Data) return nullptr;
    const meta::Type* type = signal ? meta::findType(typeId) : metaTypeAt(ctx_, b.device, b.meta);
    if (type == nullptr || (!typeId.empty() && type->id != typeId)) return nullptr;
    std::string key = std::to_string(b.device.value) + (signal ? "|s|" : "|d|") + b.meta + "|" + b.name + "|" + std::string(type->id);
    if (auto it = faces_.find(key); it != faces_.end()) return it->second;
    std::shared_ptr<MetaFace> f = makeFace(*type);
    if (!f) return nullptr;
    const doc::DeviceId dev = b.device;
    ViewContext* ctx = &ctx_;
    if (signal) {
      const std::string path = doc::tapPath(doc::ElementTap::Signal, b.name);
      f->bind(std::make_unique<LocalTarget>(*type), nullptr);
      if (f->wantsAnalysis())
        f->setAnalysis([ctx, dev, path] { return ctx->analysisFeed(dev, path); }, wakeOf(f.get()));
    } else {
      f->bind(std::make_unique<DocTarget>(ctx_, dev, b.meta, *type), ctx_.faceVoices(dev, b.meta));
      engines_.push_back({dev, b.meta, f.get()});  // TL.6: shown positions reach it (showPosition)
      if (f->wantsAnalysis()) f->setAnalysis([ctx, dev] { return ctx->analysisFeed(dev); }, wakeOf(f.get()));
    }
    faces_.emplace(std::move(key), f);
    return f;
  }

  // GU.5: whether a wire drives the control (the context's index of the cables' ends, AQ.6: one for every panel, made
  // again only when a cable's end changes); asked once per set of cables for a resolved binding (SW.P2).
  bool driven(const doc::Binding& b) const override {
    if (b.kind != doc::BindingKind::Control || !b.meta.empty() || !ctx_.doc()) return false;
    const Resolved& r = resolved(b);
    if (const uint64_t ends = ctx_.wireEnds(); r.drivenGen != ends) {
      r.drivenGen = ends;
      r.drivenNow = ctx_.wireInto(b.device, b.name);
    }
    return r.drivenNow;
  }

  GroupResponses* responses() override {
    GroupResponses& r = ctx_.groupResponses();
    r.usePositions(this, false);  // bug-mod-ghost: the driven controls at the knob; sawGhost() tells a ghost
    usedResponses_ = true;
    return &r;
  }

  // bug-mod-ghost: a block's control as live modulation has it now (the shown position — a macro's, an automated one's
  // — moved by its param's tap through the control's curve); else the host's ring (setModulation).
  std::optional<double> ghostPosition(const doc::Binding& b) const override {
    if (b.kind != doc::BindingKind::Control || !b.meta.empty()) return PanelTarget::ghostPosition(b);
    const LiveModulation& lm = ctx_.liveModulation();
    if (!lm.now(b.device, b.name)) return PanelTarget::ghostPosition(b);  // (a host's ring, when it set one)
    const Resolved& r = resolved(b);
    if (!r.info.valid || r.how != How::Param) return std::nullopt;
    return lm.ghostPosition(b.device, b.name, std::clamp(position(b), 0.0, 1.0), r.info.curve, &r.param);
  }
  // AQ.6: moves when a control of this panel's group did (every binding is inside it: apply refuses any other).
  uint64_t modulationSerial() override {
    sync();
    return ctx_.liveModulation().refresh(modScope_, rev_, [&](doc::DeviceId id) {
      const doc::Device* d = device(id);
      for (uint32_t depth = 0; d != nullptr && depth <= doc::kMaxGroupDepth; ++depth) {
        if (d->id == group_) return true;
        d = d->group.valid() ? device(d->group) : nullptr;
      }
      return false;
    });
  }
  bool modulationLive() const override { return ctx_.liveModulation().live(); }
  void liveControl(const doc::Binding& b) override {  // CP.13a
    if (b.kind == doc::BindingKind::Control && b.meta.empty() && ctx_.liveModulation().moves(b.device, b.name)) ctx_.liveShown(b.device);
  }
  void liveStage(doc::DeviceId device) override { ctx_.liveShown(device); }
  const doc::Project* project() const override { return ctx_.doc().get(); }  // DY.2
  uint32_t laneTicks(const doc::Binding& b, LaneTick* out, uint32_t cap) const override {  // FD.11 / FD.12
    sync();
    const Resolved& r = resolved(b);
    const std::optional<LaneControl> lc = r.info.valid ? laneControl(b, r) : std::nullopt;  // SL.5: a data knob too
    if (!lc) return 0;
    const doc::LaneSpread sp = doc::laneSpread(lc->values, lc->base);
    const uint32_t mask = doc::laneOffsetMask(lc->values, lc->base);
    if (!sp.on && (mask == 0 || lane_)) return 0;  // (FD.11: offsets alone tick on the master page only)
    const ViewContext::LaneOwner o = ctx_.laneOwner(b.device);
    if (o.lanes == 0) return 0;
    const double all = lc->all;
    uint32_t n = 0;
    for (uint32_t i = 0; i < std::min<uint32_t>(o.lanes, doc::kMaxLaneTabs) && n < cap; ++i) {
      if (!sp.on && (mask >> i & 1u) == 0) continue;
      const double v = std::clamp(all + sp.at(i, o.lanes) + doc::laneOffset(lc->values, lc->base, i), 0.0, 1.0);
      if (!sp.on && v == all) continue;
      out[n++] = LaneTick{static_cast<float>(v), (o.off >> i & 1u) != 0, lane_ && *lane_ == i};
    }
    return n;
  }
  std::optional<SpreadBand> spreadBand(const doc::Binding& b) const override {  // FD.12
    sync();
    const Resolved& r = resolved(b);
    const std::optional<LaneControl> lc = r.info.valid ? laneControl(b, r) : std::nullopt;  // SL.5: a data knob too
    if (!lc) return std::nullopt;
    const doc::LaneSpread sp = doc::laneSpread(lc->values, lc->base);
    if (!sp.on || ctx_.laneOwner(b.device).lanes == 0) return std::nullopt;
    return SpreadBand{lc->all, lc->all + sp.lo, lc->all + sp.hi, lane_.has_value()};
  }
  bool spreadTool(const doc::Binding& b) const override {  // FD.12
    sync();
    if (!spreadOn_) return false;
    const Resolved& r = resolved(b);
    return r.info.valid && laneControl(b, r).has_value();
  }
  void setSpread(const doc::Binding& b, double lo, double hi) override {  // FD.12
    if (!spreadTool(b) || ctx_.doc() == nullptr) return;
    const Resolved& r = resolved(b);
    const std::optional<LaneControl> lc = laneControl(b, r);
    const std::optional<ViewContext::LaneSpreadTool> tool = ctx_.laneSpreadTool();
    doc::ops::LaneSpreadChange c;
    c.lo = lo;
    c.hi = hi;
    if (tool && !doc::laneSpread(lc->values, lc->base).on) {  // a new spread: the tool's shape and seed
      c.shape = tool->shape;
      c.seed = tool->seed;
    }
    const bool meta = lc->meta;
    const bool own = !inGesture_;
    if (own) begin(b, "Spread");
    // SL.5: a data knob's spread is its engine's lane data (one store gesture, as a control's)
    dispatch(meta ? doc::ops::setMetaFieldSpread(*ctx_.doc(), b.device, b.name, c) : doc::ops::setLaneSpread(*ctx_.doc(), b.device, c));
    const std::string field = meta ? b.name : std::string();
    if (tool && (tool->last != b.device || tool->lastField != field)) {  // the control the column's shape, re-roll and Clear act on now
      ViewContext::LaneSpreadTool t = *tool;
      t.last = b.device;
      t.lastField = field;
      ctx_.setLaneSpreadTool(t);
    }
    if (own) end();
  }
  std::optional<uint32_t> laneShown() const override {  // FD.10
    sync();
    return lane_;
  }
  uint32_t laneCount(doc::DeviceId device) const override { return ctx_.laneOwner(device).lanes; }  // SL.5
  std::optional<uint32_t> laneChannelShown() const override {  // SL.2
    sync();
    if (!lane_) return std::nullopt;
    return static_cast<uint32_t>(laneShape_.of(*lane_).first);
  }
  const doc::DeviceLibrary* deviceLibrary() const override { return ctx_.deviceLibrary(); }

  bool hasVisualizer() const override { return ctx_.visualizerPort() != nullptr && menuHost() != nullptr; }  // VS.11
  void openVisualizer(doc::DeviceId eq) override {
    const doc::DeviceLoc l = ctx_.doc() ? doc::findDevice(*ctx_.doc(), eq) : doc::DeviceLoc{};
    if (ui::Widget* host = menuHost(); host != nullptr && l.track != nullptr) views::openVisualizer(*host, ctx_, l.track->id, eq);
  }
  bool run(const EditBuilder& build) override {
    if (!build || ctx_.doc() == nullptr) return false;
    const doc::ops::EditResult e = build(*ctx_.doc(), ctx_.store().ids());
    if (!e) {
      notice(e.error().message);
      return false;
    }
    if (e->empty()) return true;
    if (Status st = ctx_.store().dispatch(e->command); !st) {
      notice(st.error().message);
      return false;
    }
    return true;
  }

  bool connect(const doc::Binding& from, const doc::Binding& to) override {
    if (from.kind != doc::BindingKind::Signal || to.kind != doc::BindingKind::Control || !from.meta.empty() || !to.meta.empty()) {
      notice("A mod source makes a cable into a control");
      return false;
    }
    doc::Wire w;
    w.from = from.device;
    w.port = from.name;
    w.to = to.device;
    w.param = to.name;
    w = doc::canonicalWire(*ctx_.doc(), std::move(w), ctx_.deviceLibrary());  // (two main ports: a main link)
    const doc::ops::EditResult e = doc::ops::connect(*ctx_.doc(), ctx_.store().ids(), std::move(w));
    if (!e) {
      notice(e.error().message);
      return false;
    }
    if (e->empty()) return false;
    if (Status st = ctx_.store().dispatch(e->command); !st) {
      notice(st.error().message);
      return false;
    }
    return true;
  }

private:
  enum class How : uint8_t { None, Param, MetaParam, GroupSetting, Const, MetaSetting, Active, MetaData,  // CV.2: a data knob
                            GroupMix };  // BR22.B: a group's offered Mix (panel.h offersGroupMix)
  struct Resolved {
    doc::Binding b;
    uint64_t rev = 0;
    BoundInfo info;
    How how = How::None;
    const doc::Device* device = nullptr;
    devices::ParamInfo param;
    const meta::Type* type = nullptr;
    size_t index = 0;
    double def = 0.0;
    std::string unit;
    std::string maxLabel;  // BR.X: a data knob's top word (meta::DataFieldSpec::maxLabel)
    doc::DevicePtr seenDevice, seenGroup;  // what it was resolved from (held: compared by identity)
    mutable double metaPos = 0.0;  // SW.P2: How::MetaParam's position, read once per resolution (curves per read were a
    mutable bool metaPosValid = false;  // fifth of a 64-track fitted frame)
    mutable uint64_t strokesRev = 0;  // strokes()' answer for rev_ strokesRev
    mutable std::optional<double> strokesAt;
    mutable uint64_t drivenGen = 0;  // SW.P2: driven()'s answer for ViewContext::wireEnds() drivenGen
    mutable bool drivenNow = false;
  };
  struct Pending {
    doc::Binding b;
    double position = 0.0;
  };
  // A control a rack's macro drives: the mapping's range as the document has it now, the rack and the macro's value block.
  struct Mapped {
    doc::DeviceId rack, block;
    uint32_t macro = 0;
    double min = 0.0, max = 1.0;
  };
  const ViewContext::MacroMapping* mapping(const doc::Binding& b) const {
    return b.kind == doc::BindingKind::Control && b.meta.empty() ? ctx_.macroMapping(b.device, b.name) : nullptr;
  }
  std::optional<Mapped> mapped(const doc::Binding& b) const {
    const ViewContext::MacroMapping* m = mapping(b);
    if (m == nullptr) return std::nullopt;
    const doc::Device* d = blockAt(m->device);
    const doc::DeviceValue* own = d != nullptr ? d->param(m->param) : nullptr;
    const doc::Wire* w = doc::findWire(*ctx_.doc(), m->wire);
    const double min = own != nullptr ? own->value : 0.0;  // (racks.h "macros": a RackMapping's min and max)
    return Mapped{m->rack, m->block, m->macro, min, min + (w != nullptr ? w->amount : 0.0)};
  }
  // Block `id` of the current document: one of the panel's track, else any.
  const doc::Device* blockAt(doc::DeviceId id) const {
    sync();
    const doc::Device* d = device(id);
    return d != nullptr ? d : ctx_.findDevice(id).device;
  }
  // A value block's knob position as played: its own plus what Depth wires (an outer rack's macro) add.
  double played(doc::DeviceId block, uint32_t depth) const {
    const doc::Device* d = blockAt(block);
    if (d == nullptr) return 0.0;
    const doc::DeviceValue* v = d->param(doc::kValueParam);
    double pos = v != nullptr ? v->value : 0.0;
    if (depth < 16 && ctx_.wireInto(block, doc::kValueParam))  // (most macros have no cable: no walk then)
      for (const doc::Wire& w : doc::wiresOf(*ctx_.doc()))
        if (!w.toMixer() && w.to == block && w.param == doc::kValueParam && w.depth() && !w.fromNoteSource()) {
          const double x = played(w.from, depth + 1);  // (a value block's 0 … 1: MD.1's normalisation)
          pos += w.amount * (w.bipolar ? 2.0 * x - 1.0 : x);
        }
    return std::clamp(pos, 0.0, 1.0);
  }

  mutable uint64_t replacedOf_ = 0;  // MX.5: replaced()'s index (made for ViewContext::wireEnds())
  mutable std::vector<uint32_t> replaced_;

  void sync() const {
    const doc::Snapshot& s = ctx_.doc();
    const uint64_t tabs = ctx_.laneTabSerial();
    if (s == seen_ && tabs == laneSerial_) return;
    ++rev_;
    if (s != seen_) {
      const doc::Snapshot before = std::exchange(seen_, s);  // (blocks_ points into it, and is compared with the new track's)
      blocks_ = ctx_.trackBlocks(group_);  // SS.8b: one for all panels of the track (its document is held: seen_)
      list_ = blocks_ != nullptr ? &blocks_->track->devices : nullptr;
    }
    laneSerial_ = tabs;
    // FD.10: the selected lane applies when its module is this panel's group or holds it (a value block's knob, a band
    // inside an EQ). FD.12: so does the spread tool.
    auto holds = [&](doc::DeviceId module) {
      const doc::Device* d = device(group_);
      for (uint32_t depth = 0; d != nullptr && depth <= doc::kMaxGroupDepth; ++depth) {
        if (d->id == module) return true;
        d = d->group.valid() ? device(d->group) : nullptr;
      }
      return false;
    };
    lane_.reset();
    laneShape_ = {};
    if (const std::optional<ViewContext::LaneTab> t = ctx_.laneTab(); t && holds(t->module)) {
      lane_ = t->lane;
      laneShape_ = ctx_.laneShapeOn(t->module);  // SL.2: the tab module's cable (lane → channels)
    }
    const std::optional<ViewContext::LaneSpreadTool> tool = ctx_.laneSpreadTool();
    spreadOn_ = tool && tool->on && holds(tool->module);
  }
  // FD.12: the lane count a spread of `d` is placed over (0 without a spread: lanePosition then needs none).
  uint32_t spreadLanes(const doc::Device& d) const { return doc::laneSpread(d).on ? ctx_.laneOwner(d.id).lanes : 0u; }
  // FD.10 / SL.5: a control's LANES — where its lane offsets and spread are stored (lanes.h "Lane tabs", "Lane data"):
  // a value block's `value` (its params), a native engine's data knob (its "" instance's laneValues, by the field's
  // name); `all`: All's knob position. None: the control has no lanes (any other, a macro-mapped one).
  struct LaneControl {
    std::span<const doc::DeviceValue> values;
    std::string_view base;
    double all = 0.0;
    bool meta = false;  // a data knob
  };
  std::optional<LaneControl> laneControl(const doc::Binding& b, const Resolved& r) const {
    if (r.device == nullptr) return std::nullopt;
    const doc::Device& d = *r.device;
    if (r.how == How::Param && lanes(b, d) && mapping(b) == nullptr)
      return LaneControl{d.params, doc::kValueParam, devices::storedPosition(r.param, d), false};
    if (r.how == How::MetaData && b.meta.empty() && doc::isMetaDevice(d)) {
      const doc::MetaInstance* m = d.metaAt("");
      return LaneControl{m != nullptr ? std::span<const doc::DeviceValue>(m->laneValues) : std::span<const doc::DeviceValue>(), b.name,
                         dataPosition(b, r), true};
    }
    return std::nullopt;
  }
  uint32_t spreadLanes(const LaneControl& lc, doc::DeviceId device) const {
    return doc::laneSpread(lc.values, lc.base).on ? ctx_.laneOwner(device).lanes : 0u;
  }
  // CV.2: a data knob's All position: its record's field (absent: the field's default).
  double dataPosition(const doc::Binding& b, const Resolved& r) const {
    double v = r.def;
    if (const doc::MetaInstance* m = r.device != nullptr ? r.device->metaAt(b.meta) : nullptr; m != nullptr && m->data != nullptr)
      if (const meta::DataValue* x = m->data->field(b.name); x != nullptr && x->kind == meta::DataValue::Kind::Number) v = x->number;
    return dsp::curvePosition(r.info.curve, v, 0.0);
  }
  // FD.10: whether control `b` of `d` has lanes (a value block's `value`).
  static bool lanes(const doc::Binding& b, const doc::Device& d) noexcept {
    return b.kind == doc::BindingKind::Control && b.meta.empty() && b.name == doc::kValueParam && doc::isValueDevice(d);
  }
  const doc::DevicePtr* held(doc::DeviceId id) const noexcept {
    if (blocks_ == nullptr) return nullptr;
    const auto it = blocks_->byId.find(id.value);
    return it != blocks_->byId.end() ? it->second : nullptr;
  }
  const doc::Device* device(doc::DeviceId id) const {
    const doc::DevicePtr* d = held(id);
    return d != nullptr ? d->get() : nullptr;
  }
  doc::DevicePtr devicePtr(doc::DeviceId id) const {
    const doc::DevicePtr* d = held(id);
    return d != nullptr ? *d : nullptr;
  }
  const devices::DeviceSignature* signature(const doc::Device& d) const {
    const doc::DeviceLibrary* lib = ctx_.deviceLibrary();
    if (lib == nullptr) return nullptr;
    const graph::Patch* patch = lib->patchOf(d);
    if (patch == nullptr) return nullptr;
    auto it = sigs_.find(patch);
    if (it == sigs_.end()) {
      it = sigs_.emplace(patch, std::make_unique<devices::DeviceSignature>(devices::signatureOf(*patch))).first;
    }
    return it->second.get();
  }

  const Resolved& resolved(const doc::Binding& b) const {
    sync();
    // SW.P2: a key reads one binding several times in a row (info, position, driven, rings …): the last one's entry
    // first (map nodes keep their address; cleared with the map).
    Resolved& r = lastKey_ == &b ? *lastEntry_ : cache_[&b];
    lastKey_ = &b, lastEntry_ = &r;
    if (r.rev == rev_ && r.b == b) return r;
    // A new snapshot in which neither the bound block nor the group changed (a persistent document: the same objects,
    // held here, so compared by identity): the resolution holds — a param write elsewhere re-resolves nothing.
    doc::DevicePtr d = devicePtr(b.device), g = devicePtr(group_);
    if (r.rev != 0 && r.b == b && r.seenDevice == d && r.seenGroup == g) {
      r.rev = rev_;
      return r;
    }
    r = Resolved{};
    r.b = b;
    r.rev = rev_;
    r.seenDevice = std::move(d);
    r.seenGroup = std::move(g);
    resolve(b, r);
    if (r.info.valid && r.device != nullptr) r.info.help = helpOf(b, *r.device);
    r.info.generation = ++generation_;
    return r;
  }

  // SW.U2: the control's help line — doc::controlHelp of what defines it and its name (a value block's or an activator's:
  // the block's name; else the param / setting). Asked in turn: the bound block's group (its module key, or for a plain
  // group its name: the shared "Sidechain" section), the panel's group, the block itself when it is a module.
  std::string_view helpOf(const doc::Binding& b, const doc::Device& d) const {
    const bool byBlock = (b.name == doc::kValueParam && doc::isValueDevice(d)) || b.name == doc::kActiveSetting;
    const std::string_view key = byBlock ? std::string_view(d.name) : std::string_view(b.name);
    if (key.empty()) return {};
    if ((byBlock && doc::isGroupMixBlock(d)) || (b.name == doc::kGroupMixSetting && doc::isGroupDevice(d))) return doc::controlHelp("*", "strip mix");  // BR21.B: the strip's Mix
    const doc::Device* parent = d.group.valid() ? device(d.group) : nullptr;
    const doc::Device* panel = device(group_);
    const std::string_view parentKey = parent == nullptr ? std::string_view{} : !parent->module.empty() ? std::string_view(parent->module)
                                                                                                      : std::string_view(parent->name);
    for (const std::string_view m : {parentKey, panel != nullptr ? std::string_view(panel->module) : std::string_view{}, std::string_view(d.module)})
      if (!m.empty())
        if (const std::string_view h = doc::controlHelp(m, key); !h.empty()) return h;
    return doc::controlHelp("*", key);  // (the strip's OS)
  }

  void resolve(const doc::Binding& b, Resolved& r) const {
    const doc::Device* d = device(b.device);
    const doc::Device* g = device(group_);
    if (d == nullptr || g == nullptr || !doc::bindingAllowed(lastList(), group_, b)) return;
    r.device = d;
    BoundInfo& i = r.info;
    if (b.kind == doc::BindingKind::Control) {
      if (b.meta.empty()) {
        const devices::DeviceSignature* sig = signature(*d);
        const devices::ParamInfo* pi = sig != nullptr ? sig->findParam(b.name) : nullptr;
        if (pi == nullptr) return;
        r.how = How::Param;
        r.param = *pi;
        // A value block is its one control: its own name (when it has one) is the control's.
        i.label = doc::isValueDevice(*d) && !d->name.empty() ? d->name : pi->label;
        i.curve = devices::storedCurve(*pi, *d);
        // (a value block's curve is what the block is — set where it was made — not a knob switched off its default)
        i.curveSwitched = !doc::isValueDevice(*d) && !(i.curve == pi->declared);
        i.isSwitch = pi->isBool;
        i.steps = pi->isBool ? 2 : pi->steps;
        i.choices = pi->choices;  // AP.2: @choices (a menu's items)
        i.editable = true;
      } else {
        const meta::Type* t = metaTypeAt(ctx_, b.device, b.meta);
        const int32_t k = t != nullptr ? t->paramIndex(b.name) : -1;
        if (k < 0) return;
        r.how = How::MetaParam;
        r.type = t;
        r.index = static_cast<size_t>(k);
        const meta::ParamSpec& ps = t->params[r.index];
        i.label = std::string(ps.label.empty() ? ps.name : ps.label);
        i.curve = meta::paramCurve(ps);
      }
      i.valid = true;
      return;
    }
    if (b.kind == doc::BindingKind::Setting) {
      i.setting = true;
      if (b.name == doc::kActiveSetting) {  // SM.11: the block's activator (any block)
        if (!b.meta.empty()) return;
        r.how = How::Active;
        r.def = 1.0;
        i.label = d->name.empty() ? std::string("On") : d->name;
        i.curve = linearOver(0.0, 1.0, 1.0);
        i.choices = {"Off", "On"};
        i.isSwitch = true;
        i.steps = 2;
      } else if (doc::isGroupDevice(*d) && b.meta.empty() && b.name == doc::kGroupMixSetting) {
        // BR22.B: edited as a param (heard and drawn while dragged): the block it makes is one.
        r.how = How::GroupMix;
        i.setting = false;
        i.label = "Mix";
        i.curve = dsp::curvePreset(dsp::CurvePreset::Linear, 0.0, 1.0);
        i.curve.unit = dsp::CurveUnit::Percent;
      } else if (doc::isGroupDevice(*d) && b.meta.empty()) {
        const doc::SettingSpec* s = doc::groupSetting(b.name);
        if (s == nullptr) return;
        r.how = How::GroupSetting;
        r.def = s->def;
        r.unit = std::string(s->unit);
        i.label = std::string(s->label);
        i.curve = linearOver(s->min, s->max, s->step);
        for (const std::string_view c : s->choices) i.choices.emplace_back(c);
        i.isSwitch = s->isSwitch();
        i.steps = s->step > 0.0 ? static_cast<int32_t>(std::lround((s->max - s->min) / s->step)) + 1 : 0;
      } else if (!b.meta.empty() || doc::isMetaDevice(*d)) {  // NZ.1: a native engine's own settings too (path "")
        const meta::Type* t = metaTypeAt(ctx_, b.device, b.meta);
        const int32_t k = t != nullptr ? t->settingIndex(b.name) : -1;
        if (const int32_t f = k < 0 && t != nullptr ? t->dataFieldIndex(b.name) : -1; f >= 0) {
          // CV.2: a DATA KNOB (meta::DataFieldSpec): a field of the engine's data record, previewed like a setting and
          // committed once per gesture as a data write (no recompile).
          const meta::DataFieldSpec& fs = t->dataFields[static_cast<size_t>(f)];
          r.how = How::MetaData;
          r.type = t;
          r.index = static_cast<size_t>(f);
          r.def = fs.def;
          r.maxLabel = std::string(fs.maxLabel);
          i.label = std::string(fs.label.empty() ? fs.name : fs.label);
          i.curve = meta::dataFieldCurve(fs);
          i.steps = fs.steps >= 2 ? static_cast<int32_t>(fs.steps) : 0;
          i.isSwitch = fs.steps == 2 && fs.min == 0.0 && fs.max == 1.0;
          i.valid = true;
          return;
        }
        if (k < 0) return;
        const meta::SettingSpec& ss = t->settings[static_cast<size_t>(k)];
        r.how = How::MetaSetting;
        r.type = t;
        r.def = ss.def;
        i.label = std::string(ss.label.empty() ? ss.name : ss.label);
        const double step = ss.steps >= 2 ? (ss.max - ss.min) / static_cast<double>(ss.steps - 1) : 0.0;
        i.curve = linearOver(ss.min, ss.max, step);
        i.steps = ss.steps >= 2 ? static_cast<int32_t>(ss.steps) : 0;
      } else if (doc::isPluginDevice(*d) && b.meta.empty() && b.name == doc::kPluginPitchOutSetting) {  // VP.5
        r.how = How::Const;
        r.def = d->plugin ? static_cast<double>(doc::defaultPitchOut(*d->plugin)) : 1.0;
        i.label = "Pitch out";
        i.curve = linearOver(1.0, 4.0, 1.0);
        i.choices = {"MPE", "Tuning", "Raw", "MTS-ESP"};  // VP.11: MTS-ESP
        // VP.13a (review L10): Tuning is offered only to a plugin that takes a tuning expression (checkPluginPitchOut).
        if (!(d->plugin && d->plugin->noteTuning)) i.unavailable = {"", "no tuning expression", "", ""};
        i.steps = 4;
      } else if (const doc::NoteParamSpec* ns = noteSetting(*d, b.name)) {  // AP.6: a note device's declared setting
        r.how = How::Const;
        r.def = ns->def;
        i.label = ns->label;
        i.curve = linearOver(ns->min, ns->max, ns->isBool ? 1.0 : ns->step);
        i.choices = ns->choices;
        // GL.6: the Drum Sequencer's Grouping names the groupings of the beat count it plays
        if (b.name == "grouping")
          if (std::vector<std::string> items = doc::drumGroupingChoices(*ctx_.doc(), b.device); !items.empty()) i.choices = std::move(items);
        i.isSwitch = ns->isBool;
        i.steps = ns->isBool ? 2 : ns->step > 0.0 ? static_cast<int32_t>(std::lround((ns->max - ns->min) / ns->step)) + 1 : 0;
      } else {
        const devices::DeviceSignature* sig = signature(*d);
        const devices::ConstInfo* ci = sig != nullptr ? sig->findConst(b.name) : nullptr;
        if (ci == nullptr) return;
        r.how = How::Const;
        r.def = ci->def;
        i.label = ci->name;
        // A `real const` declares no range: 0 … max(1, 2·|default|) (a menu's "items" give its choices).
        i.curve = linearOver(std::min(0.0, ci->def), std::max(1.0, 2.0 * std::fabs(ci->def)), 0.0);
      }
      i.valid = true;
      return;
    }
    // Data / Signal / Panel / Input: shown, not edited by the generic kinds (a Panel binding: the child group's name; an
    // Input binding, DY.2: the block's name, with the input's when it is not the main one).
    i.label = b.kind == doc::BindingKind::Panel ? d->name
              : b.kind == doc::BindingKind::Input ? (b.name.empty() ? d->name : d->name + " " + b.name)
                                                  : b.name;
    i.editable = false;
    i.valid = true;
  }

  // The group's track's own list (bindingAllowed needs it), of the snapshot sync() indexed.
  const std::vector<doc::DevicePtr>& lastList() const {
    static const std::vector<doc::DevicePtr> kEmpty;
    return list_ != nullptr ? *list_ : kEmpty;
  }

  // A gesture's words in the history: the ones that only say which kind of element it was ("Panel Knob") name the control instead.
  static std::string said(const char* label, const Resolved& r) {
    return std::string_view(label).starts_with("Panel ") && !r.info.label.empty() ? "Change " + r.info.label : std::string(label);
  }
  // Where a painted band's control stands ("strokes" above); none: not one, or its lane is off.
  std::optional<double> strokes(const doc::Binding& b, const Resolved& r) const {
    if (r.how != How::Param || lane_ || r.device == nullptr || !r.device->group.valid() || b.name != doc::kValueParam) return std::nullopt;
    if (r.strokesRev != rev_) {
      r.strokesRev = rev_;
      const doc::Device* band = doc::bandRole(*r.device) != doc::BandRole::None ? device(r.device->group) : nullptr;
      r.strokesAt = band != nullptr && band->setting(doc::kBandStrokesSetting) != nullptr ? doc::ops::strokesPosition(*ctx_.doc(), b.device) : std::nullopt;
    }
    if (!r.strokesAt || ctx_.automationOverridden(doc::ParamRef::device(b.device, doc::kValueParam))) return std::nullopt;
    return r.strokesAt;
  }
  // A painted band's control taken hold of: it stood at `at`, which is what the band does at the playhead, and its strokes turn by
  // where the band does the most (`from`). Both go the same way: Frequency, Q and Gain by a factor, Threshold by a number of dB. A
  // gain next to nothing has no factor worth the name (from 0.1 dB, a pixel would double every stroke): by a number of dB too.
  struct Grip {
    doc::Binding b;
    double at = 0.0, from = 0.0;
    bool factor = true;
    double now = 0.0;  // where it is held

    static double to(const dsp::Curve& c, double a, double b, bool factor, double x) {  // where b goes when a goes to x
      if (a == b) return x;
      if (std::fabs(x - a) < 1e-9) return b;  // (back where it began: exactly as it was)
      const auto units = [&](double p) { return dsp::evalCurveUnits(c, std::clamp(p, 0.0, 1.0)); };
      const double u = factor ? units(b) * units(x) / units(a) : units(b) + units(x) - units(a);
      return std::clamp(dsp::curvePosition(c, dsp::curveOutput(c, u), b), 0.0, 1.0);
    }
    double most(const dsp::Curve& c, double x) const { return to(c, at, from, factor, x); }
    double held(const dsp::Curve& c, double x) const { return to(c, from, at, factor, x); }
  };
  static std::optional<Grip> grip(const doc::Project& p, const doc::Binding& b, const Resolved& r, std::optional<double> at) {
    const std::optional<double> from = doc::ops::strokesPosition(p, b.device);
    if (!from) return std::nullopt;
    Grip g{b, at.value_or(*from), *from, true, 0.0};
    const doc::BandRole role = doc::bandRole(*r.device);
    const double a = std::fabs(dsp::evalCurveUnits(r.info.curve, g.at)), most = std::fabs(dsp::evalCurveUnits(r.info.curve, *from));
    g.factor = role != doc::BandRole::Threshold && a >= (role == doc::BandRole::Gain ? std::max(doc::ops::kStrokesLeastDb, 0.25 * most) : 1e-9);
    return g;
  }
  // One step of a drag on it: the strokes from the document the gesture began on; it stays in the hand, as far as they go.
  void drag(const doc::Binding& b, const Resolved& r, double position) {
    auto g = std::find_if(grips_.begin(), grips_.end(), [&](const Grip& x) { return x.b == b; });
    if (g == grips_.end()) {
      const auto at = std::find_if(held_.begin(), held_.end(), [&](const auto& x) { return x.first == b; });
      const std::optional<Grip> made = grip(*strokesFrom_, b, r, at != held_.end() ? std::optional<double>(at->second) : std::nullopt);
      if (!made) return;
      g = grips_.insert(grips_.end(), *made);
    }
    const dsp::Curve curve = r.info.curve;  // (the edit resolves it anew)
    ctx_.setStatus(std::string(doc::ops::kStrokesTurned));
    const size_t i = static_cast<size_t>(g - grips_.begin());
    dispatch(doc::ops::turnStrokes(*strokesFrom_, b.device, g->most(curve, position)));
    if (i < grips_.size())
      if (const std::optional<double> is = doc::ops::strokesPosition(*ctx_.doc(), grips_[i].b.device)) grips_[i].now = grips_[i].held(curve, *is);
  }
  void letGo() {
    strokesFrom_.reset();
    held_.clear();
    grips_.clear();
  }
  doc::ops::EditResult paramEdit(const doc::Binding& b, const Resolved& r, double position) const {
    const doc::Project& p = *ctx_.doc();
    if (strokes(b, r)) {
      ctx_.setStatus(std::string(doc::ops::kStrokesTurned));
      const std::optional<double> at = shownPosition(b);
      const doc::Snapshot from = ctx_.settledDoc();
      const Resolved& is = resolved(b);  // (of that one)
      if (is.device == nullptr) return doc::ops::turnStrokes(*from, b.device, position);
      const std::optional<Grip> g = grip(*from, b, is, at);
      return doc::ops::turnStrokes(*from, b.device, g ? g->most(is.info.curve, position) : position);
    }
    if (r.how == How::MetaParam) return doc::ops::setMetaParam(p, b.device, b.meta, r.type->id, b.name, position);
    if (r.how == How::GroupMix) return doc::ops::setGroupMix(p, ctx_.store().ids(), b.device, position);
    // FD.11: a lane page: the lane's offset from All (made by the first edit). A control that chooses what the module
    // does (a literal: one value for every lane) sets All, and says so.
    if (lane_ && r.device != nullptr && lanes(b, *r.device)) {
      doc::ops::EditResult e = doc::ops::setLaneParam(p, b.device, *lane_, position);
      if (e) return e;
      ctx_.setStatus(e.error().message);
    }
    // EQ.3 / EQ.4: the EQ's Mode block (its eqRole) is set through ops::setEqMode — the first split copies chain A into
    // the empty chain B (one step) — whatever control shows it (the panel's Mode menu, a knob a user placed).
    if (r.device != nullptr && doc::isValueDevice(*r.device) && b.name == doc::kValueParam && doc::eqRole(*r.device) == doc::EqRole::Mode &&
        r.device->group.valid() && doc::eqInfo(p, r.device->group)) {
      const double v = std::round(dsp::evalCurveUnits(r.info.curve, std::clamp(position, 0.0, 1.0)));
      return doc::ops::setEqMode(p, ctx_.store().ids(), r.device->group, static_cast<doc::EqMode>(std::clamp(v, 0.0, 2.0)));
    }
    // VS.11: a band's Type and Dynamic blocks through their ops, once it has a dynamic part: which type it is decides whether
    // it answers to the sound, and with that what its panels show and what the EQ's input declares.
    if (r.device != nullptr && doc::isValueDevice(*r.device) && b.name == doc::kValueParam && r.device->group.valid()) {
      const doc::BandRole role = doc::bandRole(*r.device);
      if (role == doc::BandRole::Type || role == doc::BandRole::Dynamic)
        if (const std::optional<doc::BandInfo> band = doc::bandInfo(p, r.device->group); band && band->dynamic.valid()) {
          const double v = std::round(dsp::evalCurveUnits(r.info.curve, std::clamp(position, 0.0, 1.0)));
          return role == doc::BandRole::Type ? doc::ops::setBandType(p, band->group, static_cast<uint32_t>(std::clamp(v, 0.0, 7.0)))
                                             : doc::ops::setBandDynamic(p, ctx_.store().ids(), band->group, v >= 0.5);
        }
    }
    if (const std::optional<Mapped> m = mapped(b)) {  // the macro turns (the inverse of its mapping)
      const double span = m->max - m->min;
      const double x = std::abs(span) < 1e-9 ? 0.0 : std::clamp((position - m->min) / span, 0.0, 1.0);
      return doc::ops::setMacroValue(p, m->rack, m->macro, x * doc::kMacroMax);
    }
    return doc::ops::setDeviceParam(p, b.device, b.name, position);
  }
  const doc::Device* groupMix() const {  // the group's Mix block now (never a cached one: a drag makes it)
    const doc::DeviceLoc l = ctx_.doc() ? doc::findDevice(*ctx_.doc(), group_) : doc::DeviceLoc{};
    return l.track != nullptr ? doc::groupMixBlockOf(*l.track, group_) : nullptr;
  }

  doc::ops::EditResult settingEdit(const doc::Binding& b, const Resolved& r, double position) const {
    const doc::Project& p = *ctx_.doc();
    const double v = settingValue(r.info.curve, position);
    if (r.how == How::Active) {
      const doc::DeviceId one[] = {b.device};
      return doc::ops::setDevicesActive(p, one, v >= 0.5);
    }
    if (r.how == How::MetaSetting) return doc::ops::setMetaSetting(p, b.device, b.meta, r.type->id, b.name, v);
    if (r.how == How::MetaData && lane_ && laneControl(b, r)) {  // SL.5: a lane page: the lane's offset from All
      doc::ops::EditResult e = doc::ops::setMetaLaneField(p, b.device, b.name, *lane_, std::clamp(position, 0.0, 1.0));
      if (e) return e;
      ctx_.setStatus(e.error().message);
    }
    if (r.how == How::MetaData) {  // CV.2: the record with the field set (a whole switch's value rounded)
      const doc::MetaInstance* m = r.device != nullptr ? r.device->metaAt(b.meta) : nullptr;
      meta::DataValue rec = m != nullptr && m->data != nullptr && m->data->kind == meta::DataValue::Kind::Record ? *m->data
                            : r.type->defaultData != nullptr                                                   ? *r.type->defaultData()
                                                                                                            : meta::DataValue::record({});
      const double x = r.info.steps >= 2 ? std::round(v) : v;
      bool found = false;
      for (auto& [k, f] : rec.fields)
        if (k == b.name) {
          f = meta::DataValue::num(x);
          found = true;
        }
      if (!found) {
        rec.fields.emplace_back(b.name, meta::DataValue::num(x));
        std::sort(rec.fields.begin(), rec.fields.end(), [](const auto& a, const auto& c) { return a.first < c.first; });
      }
      return doc::ops::setMetaData(p, b.device, b.meta, r.type->id, std::make_shared<const meta::DataValue>(std::move(rec)));
    }
    return doc::ops::setDeviceSetting(p, b.device, b.name, v);
  }
  void dispatch(const doc::ops::EditResult& e) {
    if (!e) {
      notice(e.error().message);
      return;
    }
    if (e->empty()) return;
    if (Status s = ctx_.store().dispatch(e->command); !s) notice(s.error().message);
  }

  ViewContext& ctx_;
  doc::DeviceId group_;
  std::function<ui::Widget*()> host_;
  bool mixDrag_ = false;  // BR22.B: this gesture edits the offered Mix
  mutable doc::Snapshot seen_;
  mutable uint64_t rev_ = 0;
  mutable uint64_t laneSerial_ = ~uint64_t{0};  // FD.10: ViewContext::laneTabSerial at the last sync
  mutable std::optional<uint32_t> lane_;        // the lane this panel shows (none: All)
  mutable doc::LaneShape laneShape_;            // SL.2: … on a cable of this shape (lane_ only)
  mutable bool spreadOn_ = false;               // FD.12: the spread tool is on for this panel's module
  mutable std::shared_ptr<const ViewContext::TrackBlocks> blocks_;  // of the held snapshot's track
  mutable uint64_t generation_ = 0;
  mutable const std::vector<doc::DevicePtr>* list_ = nullptr;
  mutable std::unordered_map<const graph::Patch*, std::unique_ptr<devices::DeviceSignature>> sigs_;
  mutable std::unordered_map<const doc::Binding*, Resolved> cache_;
  ModulationScope modScope_;  // AQ.6: the modulated controls of the group (modulationSerial)
  mutable const doc::Binding* lastKey_ = nullptr;  // SW.P2: resolved()'s last entry
  mutable Resolved* lastEntry_ = nullptr;
  std::vector<Pending> pending_;
  bool inGesture_ = false, storeGesture_ = false;
  doc::Snapshot strokesFrom_;  // the document a gesture began on: a drag turns the strokes from there, not from its last step
  std::vector<Grip> grips_;    // … the painted bands' controls it holds
  std::vector<std::pair<doc::Binding, double>> held_;  // … and what was shown then
  std::unordered_map<std::string, std::shared_ptr<MetaFace>> faces_;  // GU.7: engine faces by binding and type
  struct Engine {  // TL.6: the engine faces of Data bindings (held by faces_), by device and meta path
    doc::DeviceId device;
    std::string meta;
    MetaFace* face = nullptr;
  };
  std::vector<Engine> engines_;
  std::vector<std::pair<doc::Binding, ui::ModulationRing>> rings_;    // GU.13: the host's live rings
  mutable std::vector<DepthArc> arcs_;                                // MD.1: depthArcs' answer
  DepthEditor depth_{ctx_};                                           // MD.1: the depth gestures (MD.2: shared)
  bool usedResponses_ = false;                                        // bug-mod-ghost (release at the end)
  std::vector<std::pair<doc::Binding, double>> shown_;                // GU.13: positions shown instead of the stored

  FaceHost* faceHost_ = nullptr;  // the panel's (engineFace); it owns the panel and with it this target
  std::function<void()> wakeOf(Face* f) {
    return [this, f] {
      if (faceHost_ != nullptr) faceHost_->faceNeedsUpdate(*f);
    };
  }
};

}  // namespace

void PanelTarget::setTextDraft(doc::DeviceId, TextDraft) {}  // (here: element.h only declares TextDraft)

std::unique_ptr<PanelTarget> makeDocPanelTarget(ViewContext& ctx, doc::DeviceId group, std::function<ui::Widget*()> menuHost) {
  return std::make_unique<DocPanelTarget>(ctx, group, std::move(menuHost));
}

}  // namespace pq::views::panel
