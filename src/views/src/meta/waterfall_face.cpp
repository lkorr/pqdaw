// The Waterfall face (VZ.7; docs/plans/VZ.md "VZ.7"), ported from PQ Meter (pq meter/src/modules/waterfall.cpp: draw,
// rebuildPalette, liveFrame; its options and look) into the analyser frame (analyser_face.h). Frequency × level × time:
// from the front (yaw 0) the newest curve exactly as the Spectrum draws it; turned, the history recedes as a terrain.
//
//   the terrain  up to 140 slices (80 in wireframe), picked by their ABSOLUTE number so a drawn slice stays drawn while it
//                scrolls (no flicker between interleaved sets), projected on the CPU (camera3d.h) into indexed vertex-
//                coloured strips (ui::FacePainter::meshDevice) between successive slices, painted back to front
//                (painter's order by the time axis' depth). Solid: each vertex lit by a fixed key light from the height-
//                field normal, loud areas blending toward emissive (glow), side walls, end curtains and a translucent
//                floor close the volume; the newest slice's ridge glows (three halo layers), faded out as the terrain
//                turns edge-on (where the painter's order flips). Wireframe: per-slice curves, the newest fifth glowing.
//   the leading edge  eased toward the live analysis every displayed frame (the analysis steps at ~90 Hz); the slices
//                slide by the sub-slice phase instead of stepping.
//   colour       a 64 × 64 (frequency × level) table: Heat-map (level through the colormap; Custom: stops in dB on a
//                ui::LevelAxis, VZ.2), Colormap (frequency), Blend, Spectral, Heat, Solid; saturation, hue rotate.
//   overlay      the cage, the frequency grid and dB rules at the newest slice, time labels, faded by how visible each
//                axis is.
// The camera: drag orbits (Shift pans, Ctrl rolls), Alt+wheel zooms, a double-click snaps to the nearest named view, the
// chips SPEC / SIDE / TOP / 3D snap to each; the pose is the instance's data (one undo step per gesture). Idle — the
// feed at rest, the camera still — asks for no frames. 320 × 190.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <span>
#include <string>
#include <vector>

#include "analyser_face.h"
#include "camera3d.h"
#include "pq/dsp/waterfall.h"
#include "pq/meta/registry.h"
#include "pq/ui/colormap.h"
#include "pq/ui/lines.h"
#include "pq/ui/theme.h"

namespace pq::views {

namespace {

using namespace analyser;
using sheet::kOnOff;

enum WfOpt : uint32_t {
  wFft, wMulti, wChan, wSlope, wScale, wAtt, wRel, wSpan,
  wYaw, wPitch, wRoll, wZoom, wPanX, wPanY, wFree, wPersp, wFade, wHeight, wSolid, wShade, wLine, wGlow, wGlowAmt, wGrid,
  wLabels, wCage, wFloor, wCeil, wGamma, wColour, wMap, wBase, wS2, wS3, wS4, wS5, wSat, wHue, wColS1, wColS2, wColS3, wColS4,
  wColS5, wColS6, wColCurve, wCount
};
constexpr const char* kChanNames[] = {"Mono (L+R)", "Left", "Right", "Mid", "Side"};
constexpr const char* kSlopeNames[] = {"Off", "3 dB/oct", "4.5 dB/oct", "6 dB/oct"};
constexpr float kSlopeDb[] = {0.0f, 3.0f, 4.5f, 6.0f};
constexpr const char* kColourNames[] = {"Heat-map (level)", "Colormap (freq)", "Blend", "Spectral", "Heat (level)", "Solid"};
constexpr const char* kMapNames[] = {"Magma", "Inferno", "Viridis", "Grayscale", "Ice", "Gold", "Silver", "Pastel", "Neon",
                                     "Copper", "Custom"};
const Opt kWfOpts[wCount] = {
    {"fft", "FFT size", 11, 9, 14, Opt::Pow2},
    {"multi", "Multi-resolution", 1, 0, 1, Opt::Toggle, kOnOff},
    {"chan", "Channel", 0, 0, 4, Opt::Choice, kChanNames},
    {"slope", "Slope", 0, 0, 3, Opt::Choice, kSlopeNames},
    {"scale", "Frequency scale", 0, 0, 2, Opt::Choice, dsp::kFreqScaleNames},
    {"att", "Attack", 25, 1, 200, Opt::LogNumber, nullptr, "%.0f ms"},
    {"rel", "Release", 350, 50, 2000, Opt::LogNumber, nullptr, "%.0f ms"},
    {"span", "Span", 6, 2, 18, Opt::Number, nullptr, "%.1f s", 0.1},
    {"yaw", "Yaw", 45, -180, 180, Opt::Number, nullptr, "%.0f deg", 1},
    {"pitch", "Pitch", 15, -90, 90, Opt::Number, nullptr, "%.0f deg", 1},
    {"roll", "Roll", 0, -180, 180, Opt::Number, nullptr, "%.0f deg", 1},
    {"zoom", "Zoom", 1, 0.3, 4, Opt::LogNumber, nullptr, "%.2fx"},
    {"panx", "Pan X", 0, -1.5, 1.5, Opt::Number, nullptr, "%.2f", 0.01},
    {"pany", "Pan Y", 0, -1.5, 1.5, Opt::Number, nullptr, "%.2f", 0.01},
    {"free", "Free camera", 0, 0, 1, Opt::Toggle, kOnOff},
    {"persp", "Perspective", 0, 0, 1, Opt::Number, nullptr, "%.2f", 0.01},
    {"fade", "Time fade", 0.3, 0, 1, Opt::Number, nullptr, "%.2f", 0.01},
    {"height", "Height", 1, 0, 2, Opt::Number, nullptr, "%.2f", 0.01},
    {"solid", "Solid surface", 1, 0, 1, Opt::Toggle, kOnOff},
    {"shade", "Shading", 1, 0, 1, Opt::Number, nullptr, "%.2f", 0.01},
    {"lw", "Line width", 1.6, 0.5, 4, Opt::Number, nullptr, "%.1f", 0.1},
    {"glow", "Glow", 1, 0, 1, Opt::Toggle, kOnOff},
    {"glowamt", "Glow amount", 1, 0, 2, Opt::Number, nullptr, "%.2f", 0.01},
    {"grid", "Frequency grid", 1, 0, 1, Opt::Toggle, kOnOff},
    {"labels", "Axis labels", 1, 0, 1, Opt::Toggle, kOnOff},
    {"cage", "Cage", 1, 0, 1, Opt::Toggle, kOnOff},
    {"floor", "Floor", -78, -140, -20, Opt::Number, nullptr, "%.0f dB", 1},
    {"ceil", "Ceiling", 0, -60, 12, Opt::Number, nullptr, "%.0f dB", 1},
    {"gamma", "Gamma", 1, 0.3, 3, Opt::LogNumber, nullptr, "%.2f"},
    {"col", "Colour mode", 0, 0, 5, Opt::Choice, kColourNames},
    {"map", "Colormap", 0, 0, 10, Opt::Choice, kMapNames},
    {"base", "Custom colours", 0, 0, 9, Opt::Choice, kMapNames},
    {"s2", "Stop 2", -60, -140, 12, Opt::Number, nullptr, "%.0f dB", 1},
    {"s3", "Stop 3", -45, -140, 12, Opt::Number, nullptr, "%.0f dB", 1},
    {"s4", "Stop 4", -30, -140, 12, Opt::Number, nullptr, "%.0f dB", 1},
    {"s5", "Stop 5", -12, -140, 12, Opt::Number, nullptr, "%.0f dB", 1},
    {"sat", "Saturation", 1, 0, 1, Opt::Number, nullptr, "%.2f", 0.01},
    {"hue", "Hue rotate", 0, -180, 180, Opt::Number, nullptr, "%.0f deg", 1},
    // VZ.10: the Custom ramp's stop colours, PQ waterfall's curve colour (Colour by Solid).
    sheet::colourOpt("c1", "Stop 1 colour"),
    sheet::colourOpt("c2", "Stop 2 colour"),
    sheet::colourOpt("c3", "Stop 3 colour"),
    sheet::colourOpt("c4", "Stop 4 colour"),
    sheet::colourOpt("c5", "Stop 5 colour"),
    sheet::colourOpt("c6", "Stop 6 colour"),
    sheet::colourOpt("ccurve", "Solid colour"),
};
const cam3d::NamedView kViews[4] = {{"SPEC", 0.0f, 0.0f}, {"SIDE", 90.0f, 0.0f}, {"TOP", 0.0f, 90.0f}, {"3D", 45.0f, 15.0f}};
enum WfPart : int32_t { kSnap0 = kOwnBase, kCamPart = kOwnBase + 4 };

struct Rgb {
  float r, g, b;
};
Rgb hsv(float h, float s, float v) noexcept {
  h -= std::floor(h);
  const float i = std::floor(h * 6.0f), f = h * 6.0f - i;
  const float p = v * (1.0f - s), q = v * (1.0f - s * f), t = v * (1.0f - s * (1.0f - f));
  switch (static_cast<int>(i) % 6) {
    case 0: return {v, t, p};
    case 1: return {q, v, p};
    case 2: return {p, v, t};
    case 3: return {p, q, v};
    case 4: return {t, p, v};
    default: return {v, p, q};
  }
}
Rgba pack(Rgb c, float a = 1.0f) noexcept {
  auto q = [](float x) { return static_cast<uint8_t>(std::clamp(x, 0.0f, 1.0f) * 255.0f + 0.5f); };
  return ui::rgba(q(c.r), q(c.g), q(c.b), q(a));
}
Rgba withA(Rgba c, float a) noexcept { return ui::withAlpha(c, static_cast<uint32_t>(std::clamp(a, 0.0f, 1.0f) * ui::alphaOf(c) + 0.5f)); }
Rgba brighten(Rgba c, float amt) noexcept {
  auto up = [&](uint32_t v) { return static_cast<uint8_t>(std::min(255.0f, static_cast<float>(v) + (255.0f - static_cast<float>(v)) * amt)); };
  return ui::rgba(up(ui::redOf(c)), up(ui::greenOf(c)), up(ui::blueOf(c)), static_cast<uint8_t>(ui::alphaOf(c)));
}
Rgba scaleRgb(Rgba c, float k) noexcept {
  auto ch = [&](uint32_t v) { return static_cast<uint8_t>(std::clamp(static_cast<float>(v) * k, 0.0f, 255.0f)); };
  return ui::rgba(ch(ui::redOf(c)), ch(ui::greenOf(c)), ch(ui::blueOf(c)), static_cast<uint8_t>(ui::alphaOf(c)));
}

class WaterfallFace final : public AnalyserFace {
public:
  static constexpr float kW = 320.0f, kH = 190.0f;
  static constexpr uint32_t kP = dsp::WaterfallAnalyzer::kPoints, kMax = dsp::WaterfallAnalyzer::kMaxSlices;
  explicit WaterfallFace(const meta::Type& t) : AnalyserFace(t, kW, kH, kWfOpts) {}

  // Tests.
  const cam3d::Pose& pose() const noexcept { return orbit_.pose; }
  size_t heldSlices() const noexcept { return static_cast<size_t>(std::min<uint64_t>(end_ - begin_, kMax)); }
  float newestMaxDb() const noexcept {
    if (end_ == begin_ || ring_.empty()) return -140.0f;
    const float* s = ring_.data() + static_cast<size_t>((end_ - 1) % kMax) * kP;
    return *std::max_element(s, s + kP);
  }
  dsp::WaterfallConfig configForTest() const { return wfConfig(); }
  dsp::WaterfallConfig configFor(const meta::DataValue* d) {
    loadForTest(d);
    return wfConfig();
  }
  void snapForTest(int view) {
    orbit_.snapTo(kViews[view].yaw, kViews[view].pitch);
    orbit_.pose = {kViews[view].yaw, kViews[view].pitch, 0.0f, 1.0f, 0.0f, 0.0f};
    orbit_.stopSnap();
    writePose();
  }
  uint32_t lastVertices() const noexcept { return verts_; }
  uint64_t sliceBuilds() const noexcept { return sliceBuilds_; }
  uint64_t wireBuilds() const noexcept { return wireBuilds_; }
  uint32_t wirePoints() const noexcept { return wirePoints_; }
  uint32_t wireSourcePoints() const noexcept { return wireSource_; }
  uint64_t heightBuilds() const noexcept { return heightBuilds_; }

protected:
  float sheetW() const noexcept override { return 400.0f; }
  bool hasClear() const noexcept override { return false; }
  uint32_t wantFlags() const noexcept override { return devices::kWantWaterfall; }
  void sendRequest(devices::SpectrumFeed& f) const override { f.setWaterfall(wfConfig()); }
  dsp::WaterfallConfig wfConfig() const {
    dsp::WaterfallConfig c;
    c.fftSize = 1u << std::clamp(opts_.choice(wFft), 9, 14);
    c.multiRes = opts_.on(wMulti);
    c.channel = static_cast<dsp::WaterfallChannel>(std::clamp(opts_.choice(wChan), 0, 4));
    c.slopeDbPerOct = kSlopeDb[std::clamp(opts_.choice(wSlope), 0, 3)];
    c.scale = dsp::freqScaleOf(opts_.choice(wScale));
    c.attackMs = static_cast<float>(opts_[wAtt]);
    c.releaseMs = static_cast<float>(opts_[wRel]);
    c.spanSec = static_cast<float>(opts_[wSpan]);
    return c;
  }
  void rows(int tab, std::vector<uint32_t>& out) const override {
    out.clear();
    if (tab == sheet::kAnalysis) {
      for (uint32_t i = wFft; i <= wSpan; ++i) out.push_back(i);
      return;
    }
    if (tab == sheet::kColours) {
      out.push_back(wColour);
      const int col = opts_.choice(wColour);
      if (col <= 1) {
        out.push_back(wMap);
        if (opts_.choice(wMap) == ui::Gradient::kCustomIndex)
          for (uint32_t i = wBase; i <= wColS6; i = i == wBase ? wColS1 : i + 1) out.push_back(i);
      }
      if (col == 5) out.push_back(wColCurve);
      return;
    }
    for (uint32_t i = wYaw; i <= wSolid; ++i) out.push_back(i);
    if (opts_.on(wSolid)) out.push_back(wShade);
    out.insert(out.end(), {wLine, wGlow});
    if (opts_.on(wGlow)) out.push_back(wGlowAmt);
    out.insert(out.end(), {wGrid, wLabels, wCage, wFloor, wCeil, wGamma, wColour});
    const int col = opts_.choice(wColour);
    if (col <= 1) {
      out.push_back(wMap);
      if (opts_.choice(wMap) == ui::Gradient::kCustomIndex) out.insert(out.end(), {wBase, wS2, wS3, wS4, wS5});
    }
    out.push_back(wSat);
    if (col >= 2 && col <= 4) out.push_back(wHue);
  }
  void optionSet(uint32_t o) override {
    if (o >= wS2 && o <= wS5) {
      float st[4], lo, hi;
      for (int i = 0; i < 4; ++i) st[i] = static_cast<float>(opts_[wS2 + static_cast<uint32_t>(i)]);
      ui::stopFence(st, static_cast<int>(o - wS2), levelAxis(), lo, hi);
      opts_.set(o, std::clamp(opts_[o], static_cast<double>(lo), static_cast<double>(hi)));
    }
  }
  void feedChanged() override {
    seq_ = 0;
    begin_ = end_ = 0;
    gen_ = ~0u;
    liveValid_ = false;
    ++heightGen_, ++cacheGen_;  // (another feed's slices under the same numbers: nothing cached is theirs)
  }

  // ---- reading: the new slices into the face's ring, the live curve ----
  bool readFeed(devices::SpectrumFeed& f, bool& settled) override {
    const uint64_t seq = f.waterfallRead(seq_, st_, live_, settled);
    if (seq == seq_) return false;
    seq_ = seq;
    rate_ = f.config().sampleRate;
    if (st_.generation != gen_) {  // another analysis (or the first look): read what it holds
      gen_ = st_.generation;
      begin_ = end_ = st_.slices > kMax ? st_.slices - kMax : 0;
      liveValid_ = false;
      ++heightGen_, ++cacheGen_;  // BR.U: its slices may carry the numbers of the old one's: the cache is not theirs
    }
    if (ring_.empty()) ring_.assign(static_cast<size_t>(kMax) * kP, -140.0f);
    const uint64_t from = std::max(end_, st_.slices > kMax ? st_.slices - kMax : 0);
    for (uint64_t s = from; s < st_.slices;) {
      const auto n = static_cast<uint32_t>(std::min<uint64_t>(st_.slices - s, kMax - (s % kMax)));
      const uint32_t got = f.waterfallSlices(s, n, ring_.data() + static_cast<size_t>(s % kMax) * kP);
      if (got == 0) break;
      s += got;
    }
    end_ = st_.slices;
    begin_ = std::max(begin_, end_ > kMax ? end_ - kMax : 0);
    return true;
  }
  // The leading edge eases toward the live curve (PQ liveFrame); the camera's snap eases.
  bool animate(float dt, bool fresh) override {
    bool moving = orbit_.tick(dt);
    if (live_.size() == kP) {
      if (fresh || !liveValid_) {
        edge_.assign(live_.begin(), live_.end());
        liveValid_ = true;
      } else {
        const float hopMs = 1000.0f * static_cast<float>(st_.pitch) / static_cast<float>(std::max(1.0, rate_));
        const float easeMs = std::clamp(0.6f * std::min(hopMs, 11.0f), 4.0f,
                                        std::max(4.0f, 0.5f * std::min(st_.config.attackMs, st_.config.releaseMs)));
        const float a = 1.0f - std::exp(-dt / (easeMs * 0.001f));
        for (uint32_t i = 0; i < kP; ++i) {
          const float d = live_[i] - edge_[i];
          edge_[i] += d * a;
          if (std::fabs(d) > 0.05f) moving = true;
          else edge_[i] = live_[i];
        }
      }
    }
    return moving;
  }

  // ---- the camera ----
  int32_t ownHit(Vec2 l) const noexcept override {
    if (chipsShown())  // (drawn only where labels are legible: M8)
      for (int i = 0; i < 4; ++i)
        if (inside(snapChip(i), l)) return kSnap0 + i;
    return inside(well(), l) ? kCamPart : kNone;
  }
  Rect snapChip(int i) const noexcept {
    const float x0 = 10.0f + static_cast<float>(i) * 28.0f;
    return {x0, kChipY0, x0 + 26.0f, kChipY1};
  }
  bool ownDown(int32_t part, const FacePointer& e) override {
    if (part >= kSnap0 && part < kSnap0 + 4) {
      orbit_.snapTo(kViews[part - kSnap0].yaw, kViews[part - kSnap0].pitch);
      writePose();
      return true;
    }
    if (part != kCamPart) return false;
    if (e.clicks >= 2) {
      orbit_.snapNearest(kViews, 4);
      writePose();
      return true;
    }
    const auto mode = (e.mods & ui::mod::kShift) ? cam3d::Orbit::Drag::Pan
                      : (e.mods & ui::mod::kCtrl) ? cam3d::Orbit::Drag::Roll
                                                  : cam3d::Orbit::Drag::Orbit;
    orbit_.begin(mode, e.device);
    pxW_ = (kW - 16.0f) * e.pxPerUnit;
    pxH_ = (kH - 16.0f) * e.pxPerUnit;
    lineDrag_ = true;
    beginEdit("Camera");
    return true;
  }
  bool ownDrag(const FacePointer& e) override {
    if (!lineDrag_) return false;
    orbit_.move(e.device, pxW_, pxH_);
    if (wakeHost_) wakeHost_();
    return true;
  }
  void ownUp() override {
    orbit_.end();
    writePose();  // (inside the drag's gesture: one undo step; a release snap writes where it lands)
  }
  void cancelDrag() override {
    orbit_.end();
    orbit_.stopSnap();
    AnalyserFace::cancelDrag();  // (undoes the gesture; the pose follows the data again)
    lastPose_ = {-999.0f};
  }
  bool ownWheel(const FacePointer& e) override {
    if (!(e.mods & ui::mod::kAlt) || !inside(well(), e.local)) return false;
    wheelEdit("Camera Zoom");  // a run of notches: one undo step (M5)
    orbit_.wheel(e.wheel.y);
    writePose();
    return true;
  }
  ui::Cursor ownCursor(int32_t part) const noexcept override { return part == kCamPart ? ui::Cursor::Move : ui::Cursor::Pointer; }
  bool ownDescribe(int32_t part, std::string& title, std::string& body) const override {
    if (part >= kSnap0 && part < kSnap0 + 4) {
      static const char* const kWhat[4] = {"The Spectrum's view: frequency across, level up (the newest curve).",
                                           "Time across, level up: a slice at one frequency scrolling.",
                                           "From above: frequency across, time up, coloured by level.",
                                           "The default 3D view (yaw 45, pitch 15)."};
      title = std::string("View: ") + kViews[part - kSnap0].chip;
      body = kWhat[part - kSnap0];
      return true;
    }
    if (part != kCamPart) return false;
    title = "Waterfall";
    body = "Frequency x level x time. Drag to orbit (Shift: pan, Ctrl: roll), Alt+wheel to zoom, double-click to snap to the "
           "nearest view. The signal is not changed.";
    return true;
  }

  void paintBody(ui::FacePainter& p, const ui::Theme& th, bool labels) override {
    paintScene(p, th, labels);
    if (labels)  // over the picture: the named views stay reachable from every angle; the one shown is lit (L14)
      for (int i = 0; i < 4; ++i) chipAt(p, snapChip(i), kViews[i].chip, cam3d::atView(orbit_, kViews[i]), th);
  }
  void paintScene(ui::FacePainter& p, const ui::Theme& th, bool labels);

private:
  cam3d::Pose poseOpts() const noexcept {
    return {static_cast<float>(opts_[wYaw]), static_cast<float>(opts_[wPitch]), static_cast<float>(opts_[wRoll]),
            static_cast<float>(opts_[wZoom]), static_cast<float>(opts_[wPanX]), static_cast<float>(opts_[wPanY])};
  }
  // The pose into the data — where a snap in flight lands (one write: setOption stores the whole record).
  void writePose() {
    const cam3d::Pose t = orbit_.snapping() ? snapTargetPose() : orbit_.pose;
    opts_.set(wYaw, t.yaw), opts_.set(wPitch, t.pitch), opts_.set(wRoll, t.roll);
    opts_.set(wZoom, t.zoom), opts_.set(wPanX, t.panX), opts_.set(wPanY, t.panY);
    lastPose_ = poseOpts();
    setOption(wYaw, opts_[wYaw]);
  }
  cam3d::Pose snapTargetPose() const noexcept {
    cam3d::Orbit o = orbit_;
    for (int i = 0; i < 400 && o.tick(0.1f);) ++i;
    return o.pose;
  }
  ui::LevelAxis levelAxis() const noexcept {
    const float lo = static_cast<float>(opts_[wFloor]);
    return {lo, std::max(static_cast<float>(opts_[wCeil]), lo + 10.0f), static_cast<float>(opts_[wGamma])};
  }
  void rebuildPalette();

  cam3d::Orbit orbit_;
  cam3d::Pose lastPose_{-999.0f};
  float pxW_ = 1.0f, pxH_ = 1.0f;
  devices::WaterfallState st_;
  std::vector<float> live_, edge_, ring_;
  bool liveValid_ = false;
  uint64_t seq_ = 0, begin_ = 0, end_ = 0;
  uint32_t gen_ = ~0u;
  double rate_ = 48000.0;
  // The palette and its key.
  std::vector<Rgba> pal_;
  static constexpr size_t kPalKey = 12 + (wColCurve - wColS1 + 1);
  std::array<double, kPalKey> palKey_{};
  ui::Gradient custom_;
  // Paint scratch.
  std::vector<Vec2> pts_, botPts_, ridge_, mv_;
  std::vector<Rgba> cols_, mc_;
  std::vector<float> ridgeLt_, ridgeFt_, sT_, sA_, bx_, by_;
  std::vector<int> sSi_, sSlot_, ca_, cb_, va_, vb_;
  std::vector<uint32_t> vBase_;
  std::vector<uint32_t> mi_, drawIdx_;
  uint32_t verts_ = 0;
  // BR.U: per ring slot (the live edge in slot kMax): a slice's heights, levels and lit colours at the drawn columns,
  // the heights valid for heightGen_ (the column count, the level axis: heightKey_), the colours for cacheGen_ (those,
  // the camera's rotation, the lighting and the palette: cacheKey_).
  static constexpr size_t kCacheKey = 14, kHeightKey = 5;
  std::array<float, kCacheKey> cacheKey_{};
  std::array<float, kHeightKey> heightKey_{};
  float litInvDen_ = 0.0f;
  std::vector<float> ch_, clt_;
  std::vector<Rgba> ccol_;
  std::array<uint32_t, kMax + 1> hGen_{}, colGen_{};
  std::array<uint64_t, kMax + 1> hAbs_{}, colPrev_{};
  std::array<float, kMax + 1> colDt_{};
  uint32_t cacheGen_ = 0, heightGen_ = 0, palGen_ = 0;
  uint64_t paintSerial_ = 0, sliceBuilds_ = 0, heightBuilds_ = 0;
  // BR.V: the wireframe's cache, per ring slot (the live edge in slot kMax): the slice's curve on screen relative to
  // its place on the time axis — the points a stroke needs (the others lie within the thinning's tolerance of the
  // chords between them), each with its mitre and colours — valid for wireGen_ (the plot's axes on screen, the thinning's tolerance,
  // the palette: wireKey_) and the slice's heights.
  struct WirePt {
    float x, y;    // F · fv + H · hv (device px)
    float mx, my;  // the mitred normal (ui::gradientPolyline's: capped at 2)
    Rgba base, core;
    float glow;    // 0.15 + 0.85 · level³
    uint32_t col;  // its column
  };
  static constexpr size_t kWireKey = 7;
  std::array<float, kWireKey> wireKey_{};
  std::vector<WirePt> wp_;
  std::array<uint32_t, kMax + 1> wGen_{};
  std::array<uint64_t, kMax + 1> wAbs_{};
  std::array<uint32_t, kMax + 1> wN_{};
  std::vector<int> wK0_, wK1_;
  uint32_t wireGen_ = 0, wirePoints_ = 0, wireSource_ = 0;
  uint64_t wireBuilds_ = 0;
};

void WaterfallFace::rebuildPalette() {
  constexpr int kPalF = 64, kPalL = 64;
  // (A fixed array, compared in place: no allocation per paint; L11.)
  std::array<double, kPalKey> key = {opts_[wColour], opts_[wMap], opts_[wBase], opts_[wS2], opts_[wS3], opts_[wS4], opts_[wS5],
                                     opts_[wFloor], opts_[wCeil], opts_[wGamma], opts_[wSat], opts_[wHue]};
  for (uint32_t i = wColS1; i <= wColCurve; ++i) key[12 + (i - wColS1)] = opts_[i];
  if (key == palKey_ && pal_.size() == static_cast<size_t>(kPalF) * kPalL) return;
  palKey_ = key;
  ++palGen_;
  pal_.resize(static_cast<size_t>(kPalF) * kPalL);
  const int mode = opts_.choice(wColour), map = opts_.choice(wMap);
  const ui::ColorLut* lut;
  if (map == ui::Gradient::kCustomIndex) {
    float st[4];
    for (int i = 0; i < 4; ++i) st[i] = static_cast<float>(opts_[wS2 + static_cast<uint32_t>(i)]);
    const ui::StopColours own = sheet::stopColours(opts_, wColS1, opts_.choice(wBase));
    ui::levelGradient(custom_, static_cast<ui::Colormap>(std::clamp(opts_.choice(wBase), 0, ui::kColormapCount - 1)), st, levelAxis(), &own);
    lut = &custom_.lut;
  } else {
    lut = &ui::colormapLut(static_cast<ui::Colormap>(std::clamp(map, 0, ui::kColormapCount - 1)));
  }
  Rgb curve{0.43f, 0.85f, 1.0f};
  if (const Rgba cc = opts_.colour(wColCurve, ui::rgba(110, 217, 255)); opts_[wColCurve] >= 0.0)
    curve = {ui::redOf(cc) / 255.0f, ui::greenOf(cc) / 255.0f, ui::blueOf(cc) / 255.0f};
  const float rot = static_cast<float>(opts_[wHue]) / 360.0f, sat = static_cast<float>(opts_[wSat]);
  auto fromLut = [&](float t) {
    const Rgba c = ui::lutAt(*lut, t);
    return Rgb{ui::redOf(c) / 255.0f, ui::greenOf(c) / 255.0f, ui::blueOf(c) / 255.0f};
  };
  for (int fi = 0; fi < kPalF; ++fi) {
    const float f = static_cast<float>(fi) / (kPalF - 1);
    for (int li = 0; li < kPalL; ++li) {
      const float l = static_cast<float>(li) / (kPalL - 1);
      Rgb c;
      switch (mode) {
        case 0: c = fromLut(l); break;  // Heat-map (level)
        case 1: {                        // Colormap (frequency), level as brightness
          const Rgb m = fromLut(f);
          const float lm = 0.15f + 0.85f * l;
          c = {m.r * lm, m.g * lm, m.b * lm};
          break;
        }
        case 3: c = hsv(0.92f + f * 0.80f + rot, 0.72f, 0.55f + 0.45f * l); break;  // Spectral
        case 4: {                                                                  // Heat (level)
          const float s = 0.95f - 0.75f * std::max(0.0f, l - 0.75f) * 4.0f;
          c = hsv(0.72f - 0.72f * l + rot, std::clamp(s, 0.0f, 1.0f), 0.35f + 0.65f * l);
          break;
        }
        case 5: c = {curve.r * (0.55f + 0.45f * l), curve.g * (0.55f + 0.45f * l), curve.b * (0.55f + 0.45f * l)}; break;
        default: {  // Blend
          const float s = 0.82f - 0.42f * std::max(0.0f, l - 0.7f) / 0.3f;
          c = hsv(0.95f + f * 0.72f - 0.10f * l + rot, std::clamp(s, 0.0f, 1.0f), 0.30f + 0.70f * l);
          break;
        }
      }
      if (sat < 1.0f) {
        const float lum = 0.30f * c.r + 0.59f * c.g + 0.11f * c.b;
        c = {c.r * sat + curve.r * lum * (1.0f - sat), c.g * sat + curve.g * lum * (1.0f - sat), c.b * sat + curve.b * lum * (1.0f - sat)};
      }
      pal_[static_cast<size_t>(fi) * kPalL + static_cast<size_t>(li)] = pack(c);
    }
  }
}

void WaterfallFace::paintScene(ui::FacePainter& p, const ui::Theme& /*th*/, bool labels) {
  using namespace ui::signal_theme;
  // The pose follows the data unless the camera is moving (an undo or a sheet row moves it).
  if (const cam3d::Pose q = poseOpts(); !orbit_.dragging() && !orbit_.snapping() && !(q == lastPose_)) {
    orbit_.pose = q;
    lastPose_ = q;
  }
  verts_ = 0;
  const uint64_t n64 = end_ - begin_;
  if (n64 == 0 || ring_.empty()) {
    if (labels) p.textAligned({14.0f, 32.0f}, feed_ != nullptr ? "waiting for audio..." : "plays in a track's chain", 6.0f, kGridLabel, 0.0f);
    return;
  }
  rebuildPalette();
  const ui::FaceTransform& tf = p.transform();
  const Rect plotW{8.0f, 8.0f, kW - 8.0f, kH - 8.0f};
  const Rect plot = deviceRect(p, plotW);
  const float floorDb = static_cast<float>(opts_[wFloor]), ceilDb = std::max(static_cast<float>(opts_[wCeil]), floorDb + 10.0f);
  const float gamma = static_cast<float>(opts_[wGamma]), invRange = 1.0f / (ceilDb - floorDb);
  auto levelT = [&](float db) {
    const float t = std::clamp((db - floorDb) * invRange, 0.0f, 1.0f);
    return gamma == 1.0f ? t : std::pow(t, gamma);
  };
  auto palAt = [&](float ft, float lt) {
    const int fi = std::clamp(static_cast<int>(ft * 63.0f + 0.5f), 0, 63), li = std::clamp(static_cast<int>(lt * 63.0f + 0.5f), 0, 63);
    return pal_[static_cast<size_t>(fi) * 64 + static_cast<size_t>(li)];
  };
  const cam3d::Projector proj(orbit_.pose, opts_.on(wFree), static_cast<float>(opts_[wPersp]), plot);
  const float* R = proj.R;
  // Box (F, H, T): F across at yaw 0, H up, T depth (+1 newest).
  auto P = [&](float T, float F, float H) { return proj(F, H, T); };
  const int nSlices = static_cast<int>(std::min<uint64_t>(n64, kMax));
  const uint64_t first = end_ - static_cast<uint64_t>(nSlices);
  auto sliceAt = [&](int i) { return ring_.data() + static_cast<size_t>((first + static_cast<uint64_t>(i)) % kMax) * kP; };
  const bool solid = opts_.on(wSolid);
  const int maxDrawn = std::min(nSlices, solid ? 140 : 80);
  const int step = (nSlices + maxDrawn - 1) / std::max(1, maxDrawn);
  drawIdx_.clear();
  drawIdx_.push_back(0);
  const int phase0 = static_cast<int>((static_cast<uint64_t>(step) - first % static_cast<uint64_t>(step)) % static_cast<uint64_t>(step));
  for (int i = phase0; i < nSlices - 1; i += step)
    if (i > 0) drawIdx_.push_back(static_cast<uint32_t>(i));
  if (nSlices > 1) drawIdx_.push_back(static_cast<uint32_t>(nSlices - 1));
  const int nDrawn = static_cast<int>(drawIdx_.size());
  const bool oldestFirst = R[8] >= 0.0f;
  const float edgeOn = std::clamp(std::fabs(R[8]) / 0.2f, 0.0f, 1.0f), ridgeFade = edgeOn * edgeOn * (3.0f - 2.0f * edgeOn);
  // A point per 2 device px of the plot (the terrain is 140 strips of them) — per 2 px as drawn: zoomed in (to 4×) the
  // count follows (WF.2: it did not, and the chords grew to 8 px), up to the slices' own kP columns.
  const float camZoom = std::clamp(static_cast<float>(opts_[wZoom]), 1.0f, 4.0f);
  const int drawPts = std::min<int>(kP, std::max(64, static_cast<int>((plot.x1 - plot.x0) * 0.5f * camZoom)));
  const float Hs = static_cast<float>(opts_[wHeight]), shading = static_cast<float>(opts_[wShade]);
  const bool glow = opts_.on(wGlow);
  const float glowAmt = static_cast<float>(opts_[wGlowAmt]), lineW = static_cast<float>(opts_[wLine]) * tf.scale * 0.5f;
  const float timeFade = static_cast<float>(opts_[wFade]);
  const float invDen = 1.0f / static_cast<float>(std::max(1, nSlices - 1)), dF = 2.0f / static_cast<float>(drawPts - 1);
  const int N = drawPts;
  ridge_.clear();
  ridgeLt_.clear();
  ridgeFt_.clear();
  // ---- lighting (a fixed key light, up-left-front in view space; undersides dimmed) ----
  constexpr float kLx = -0.38f, kLy = 0.62f, kLz = 0.69f;
  const float underDim = 1.0f - 0.45f * shading, emissive = 1.0f + (glow ? 0.5f * glowAmt : 0.0f);
  auto faceLit = [&](float nF, float nH, float nT) {
    float nx = R[0] * nF + R[1] * nH + R[2] * nT, ny = R[3] * nF + R[4] * nH + R[5] * nT, nz = R[6] * nF + R[7] * nH + R[8] * nT;
    const float inv = 1.0f / std::sqrt(nx * nx + ny * ny + nz * nz + 1e-12f);
    nx *= inv, ny *= inv, nz *= inv;
    float dim = 1.0f;
    if (nz < 0.0f) nx = -nx, ny = -ny, nz = -nz, dim = underDim;
    const float lit = (0.35f + 0.75f * std::max(0.0f, nx * kLx + ny * kLy + nz * kLz)) * dim;
    return 1.0f + (lit - 1.0f) * shading;
  };
  auto litColour = [&](Rgba base, float lit, float a) { return withA(lit >= 1.0f ? brighten(base, std::min(1.0f, lit - 1.0f)) : scaleRgb(base, lit), a); };
  auto shade = [&](Rgba base, float nF, float nH, float nT, float lt, float a) {
    const float lit = faceLit(nF, nH, nT);
    return litColour(base, lit + (emissive - lit) * lt * lt, a);
  };
  // ---- mesh writers (device px) ----
  auto strip = [&](const Vec2* top, const Rgba* tc, const Vec2* bot, const Rgba* bc, int n) {
    if (n < 2) return;
    mv_.clear(), mc_.clear(), mi_.clear();
    for (int i = 0; i < n; ++i) mv_.push_back(top[i]), mc_.push_back(tc[i]);
    for (int i = 0; i < n; ++i) mv_.push_back(bot[i]), mc_.push_back(bc[i]);
    for (int i = 0; i + 1 < n; ++i) {
      const uint32_t a = static_cast<uint32_t>(i), b = a + 1, c = static_cast<uint32_t>(n + i + 1), d = static_cast<uint32_t>(n + i);
      mi_.insert(mi_.end(), {a, b, c, a, c, d});
    }
    p.meshDevice(mv_, mc_, mi_);
    verts_ += static_cast<uint32_t>(mv_.size());
  };
  // WF.2: the lines (the wireframe's slices, the newest curve's ridge and their glow) through the shared antialiased
  // stroke, as the Spectrum draws its curve (ui::gradientPolyline via the painter). It was a quad per segment written
  // here: no fringe (stair-steps on every slope), no joins (gaps and overlaps at every bend). 4 vertices a point, as
  // before.
  auto polyline = [&](const Vec2* pts, const Rgba* cs, int n, float thick) {
    if (n < 2 || thick <= 0.0f) return;
    p.gradientLineDevice({pts, static_cast<size_t>(n)}, {cs, static_cast<size_t>(n)}, thick);
    verts_ += static_cast<uint32_t>(n) * 4u;
  };
  // ---- closing faces ----
  const bool floorFirst = R[7] >= 0.0f;
  auto drawFloor = [&] {
    const Vec2 q[4] = {P(-1, -1, -Hs), P(-1, 1, -Hs), P(1, 1, -Hs), P(1, -1, -Hs)};
    const Rgba fc = withA(scaleRgb(palAt(0.5f, 0.12f), 0.6f), 0.5f);
    const Rgba c4[4] = {fc, fc, fc, fc};
    const uint32_t idx[6] = {0, 1, 2, 0, 2, 3};
    p.meshDevice(q, c4, idx);
  };
  // ---- BR.U: the slices' cache ----
  // A slice's heights and lit colours depend on its data, its neighbour in the painter's order, the camera's rotation
  // and the options — not on the frame: they are kept per ring slot and only the slices that changed are computed (the
  // live edge and its neighbour every frame; all of them when the camera turns or an option moves). A frame is then a
  // projection (affine without perspective: three multiplies a vertex) and the time fade's alpha into ONE mesh with the
  // rows' vertices shared between strips — and only the columns and slices inside the clip (zoomed in on the canvas the
  // plot is wider than the window). It was every vertex computed, lit and copied three times every frame, twice over
  // (a strip's two rows each their own vertices): 123k vertices and 4.7 ms a frame at canvas zoom 8, now see
  // tests/views/test_analyser_zoom.cpp.
  {
    // The lighting's time step follows the slices held within 5 % (while the history fills it shrinks with every
    // slice: exact, every slice would be lit again at every new one).
    if (!(std::fabs(invDen - litInvDen_) <= 0.05f * litInvDen_)) litInvDen_ = invDen;
    const std::array<float, kHeightKey> hk = {static_cast<float>(N), Hs, floorDb, ceilDb, gamma};
    const std::array<float, kCacheKey> key = {R[0], R[1], R[2], R[3], R[4], R[5], R[6], R[7], R[8], shading, emissive, litInvDen_,
                                              static_cast<float>(step), static_cast<float>(palGen_)};
    const size_t want = static_cast<size_t>(kMax + 1) * static_cast<size_t>(N);
    if (hk != heightKey_ || ch_.size() != want) {
      heightKey_ = hk;
      ++heightGen_, ++cacheGen_;
      ch_.resize(want), clt_.resize(want), ccol_.resize(want);
    }
    if (key != cacheKey_) {
      cacheKey_ = key;
      ++cacheGen_;
    }
  }
  const uint64_t liveKey = (uint64_t{1} << 63) | ++paintSerial_;
  auto rowH = [&](int slot) { return ch_.data() + static_cast<size_t>(slot) * static_cast<size_t>(N); };
  auto rowLt = [&](int slot) { return clt_.data() + static_cast<size_t>(slot) * static_cast<size_t>(N); };
  auto rowCol = [&](int slot) { return ccol_.data() + static_cast<size_t>(slot) * static_cast<size_t>(N); };
  const bool liveEdge = liveValid_ && edge_.size() == kP;
  // The slot holding slice si's heights (computed if they are not the cache's).
  auto ensureH = [&](int si) {
    const bool live = liveEdge && si == nSlices - 1;
    const uint64_t abs = live ? liveKey : first + static_cast<uint64_t>(si);
    const int slot = live ? static_cast<int>(kMax) : static_cast<int>(abs % kMax);
    if (hGen_[static_cast<size_t>(slot)] == heightGen_ && hAbs_[static_cast<size_t>(slot)] == abs) return slot;
    const float* lvl = live ? edge_.data() : sliceAt(si);
    float *h = rowH(slot), *lt = rowLt(slot);
    for (int i = 0; i < N; ++i) {
      const float ft = static_cast<float>(i) / static_cast<float>(N - 1);
      const float fp = ft * (kP - 1);
      const int i0 = std::min(static_cast<int>(fp), static_cast<int>(kP) - 2);
      const float fr = fp - static_cast<float>(i0);
      const float t = levelT(lvl[i0] * (1.0f - fr) + lvl[i0 + 1] * fr);
      lt[i] = t;
      h[i] = (2.0f * t - 1.0f) * Hs;
    }
    hGen_[static_cast<size_t>(slot)] = heightGen_, hAbs_[static_cast<size_t>(slot)] = abs;
    colGen_[static_cast<size_t>(slot)] = 0;  // (its colours follow)
    wGen_[static_cast<size_t>(slot)] = 0;    // (and its wireframe curve)
    ++sliceBuilds_;
    if (!live) ++heightBuilds_;
    return slot;
  };
  // … and its lit colours (alpha 255: the time fade is the frame's), given the slice drawn before it (−1: none).
  auto ensureCol = [&](int si, int prevSi, float invDT) {
    const int slot = ensureH(si);
    const int ps = prevSi >= 0 ? ensureH(prevSi) : -1;
    const uint64_t pk = ps >= 0 ? hAbs_[static_cast<size_t>(ps)] : ~uint64_t{0};
    const auto sl = static_cast<size_t>(slot);
    if (colGen_[sl] == cacheGen_ && colPrev_[sl] == pk && colDt_[sl] == invDT) return slot;
    const float *h = rowH(slot), *lt = rowLt(slot), *ph = ps >= 0 ? rowH(ps) : nullptr;
    Rgba* col = rowCol(slot);
    const float invN = 1.0f / static_cast<float>(N - 1);
    for (int i = 0; i < N; ++i) {
      const int a = std::max(0, i - 1), b = std::min(N - 1, i + 1);
      const float dHdF = (h[b] - h[a]) / (static_cast<float>(b - a) * dF);
      const float dHdT = ph != nullptr ? (h[i] - ph[i]) * invDT : 0.0f;
      col[i] = shade(palAt(static_cast<float>(i) * invN, lt[i]), -dHdF, 1.0f, -dHdT, lt[i], 1.0f);
    }
    colGen_[sl] = cacheGen_, colPrev_[sl] = pk, colDt_[sl] = invDT;
    ++sliceBuilds_;
    return slot;
  };
  // ---- the drawn slices in the painter's order: time, fade ----
  const float phase = st_.phase;
  sSi_.resize(static_cast<size_t>(nDrawn)), sT_.resize(static_cast<size_t>(nDrawn)), sA_.resize(static_cast<size_t>(nDrawn));
  sSlot_.resize(static_cast<size_t>(nDrawn));
  for (int di = 0; di < nDrawn; ++di) {
    const int si = static_cast<int>(oldestFirst ? drawIdx_[static_cast<size_t>(di)] : drawIdx_[static_cast<size_t>(nDrawn - 1 - di)]);
    const float age = (static_cast<float>(nSlices - 1 - si) + phase) * invDen;
    sSi_[static_cast<size_t>(di)] = si;
    sA_[static_cast<size_t>(di)] = std::clamp(1.0f - age * timeFade, 0.0f, 1.0f);
    sT_[static_cast<size_t>(di)] = std::max(-1.0f, 1.0f - 2.0f * age);
  }
  // 1 / (T − the T of the slice before): between two slices on the time axis it is their distance in slices (the same
  // every frame: the cache's key); the oldest is held at the box's end while it leaves.
  auto invDTof = [&](int di) {
    if (di <= 0) return 0.0f;
    const auto d = static_cast<size_t>(di);
    const bool held = (static_cast<float>(nSlices - 1 - sSi_[d]) + phase) * invDen > 1.0f ||
                      (static_cast<float>(nSlices - 1 - sSi_[d - 1]) + phase) * invDen > 1.0f;
    const float dT = held ? sT_[d] - sT_[d - 1] : 2.0f * static_cast<float>(sSi_[d] - sSi_[d - 1]) * litInvDen_;
    return std::fabs(dT) > 1e-6f ? 1.0f / dT : 0.0f;
  };
  // ---- what the clip shows: per drawn slice its columns ca … cb (cb < ca: none; all of them under perspective) ----
  const bool affine = proj.perspK <= 0.0f;
  const Vec2 o = P(0.0f, 0.0f, 0.0f);
  const Vec2 pT = P(1.0f, 0.0f, 0.0f), pF = P(0.0f, 1.0f, 0.0f), pH = P(0.0f, 0.0f, 1.0f);
  const Vec2 tv{pT.x - o.x, pT.y - o.y}, fv{pF.x - o.x, pF.y - o.y}, hv{pH.x - o.x, pH.y - o.y};
  ca_.assign(static_cast<size_t>(nDrawn), 0), cb_.assign(static_cast<size_t>(nDrawn), N - 1);
  if (affine) {
    const ui::ClipRect cr = p.drawList().clip();
    float gapT = 0.0f;  // (a strip lies between two slices: a column is drawn if it shows at either, each widened by the gap)
    for (int di = 1; di < nDrawn; ++di) gapT = std::max(gapT, std::fabs(sT_[static_cast<size_t>(di)] - sT_[static_cast<size_t>(di - 1)]));
    const float pad = 8.0f * std::max(1.0f, lineW) + 2.0f;  // (the ridge's halo)
    const float oc[2] = {o.x, o.y}, fk[2] = {fv.x, fv.y}, tk[2] = {tv.x, tv.y};
    const float ex[2] = {std::fabs(hv.x) * Hs + std::fabs(tv.x) * gapT + pad, std::fabs(hv.y) * Hs + std::fabs(tv.y) * gapT + pad};
    const float lo[2] = {static_cast<float>(cr.x0), static_cast<float>(cr.y0)}, hi[2] = {static_cast<float>(cr.x1), static_cast<float>(cr.y1)};
    for (int di = 0; di < nDrawn; ++di) {
      float Fa = -1.0f, Fb = 1.0f;
      for (int ax = 0; ax < 2; ++ax) {  // F with lo ≤ o + T·tv + F·fv ± ex ≤ hi
        const float c = oc[ax] + sT_[static_cast<size_t>(di)] * tk[ax];
        if (std::fabs(fk[ax]) < 1e-6f) {
          if (c + ex[ax] < lo[ax] || c - ex[ax] > hi[ax]) Fa = 1.0f, Fb = -1.0f;
          continue;
        }
        float v0 = (lo[ax] - ex[ax] - c) / fk[ax], v1 = (hi[ax] + ex[ax] - c) / fk[ax];
        if (v0 > v1) std::swap(v0, v1);
        Fa = std::max(Fa, v0), Fb = std::min(Fb, v1);
      }
      if (Fa > Fb) {
        ca_[static_cast<size_t>(di)] = 0, cb_[static_cast<size_t>(di)] = -1;
        continue;
      }
      const int a = std::clamp(static_cast<int>(std::floor((Fa + 1.0f) * 0.5f * static_cast<float>(N - 1))) - 1, 0, N - 2);
      ca_[static_cast<size_t>(di)] = a;
      cb_[static_cast<size_t>(di)] = std::clamp(static_cast<int>(std::ceil((Fb + 1.0f) * 0.5f * static_cast<float>(N - 1))) + 1, a + 1, N - 1);
    }
  }
  const float invN1 = 1.0f / static_cast<float>(N - 1);
  // A slice's columns a … b on screen.
  auto rowPts = [&](int di, int a, int b, Vec2* out) {
    const float* h = rowH(sSlot_[static_cast<size_t>(di)]);
    const float T = sT_[static_cast<size_t>(di)];
    for (int i = a; i <= b; ++i) out[i - a] = P(T, 2.0f * static_cast<float>(i) * invN1 - 1.0f, h[i]);
  };
  auto curtain = [&](int di, float outT) {
    const float a = sA_[static_cast<size_t>(di)] * ridgeFade;
    const int c0 = ca_[static_cast<size_t>(di)], n = cb_[static_cast<size_t>(di)] - c0 + 1;
    if (a <= 0.004f || n < 2) return;
    static thread_local std::vector<Rgba> topC, botC;
    pts_.resize(static_cast<size_t>(n)), botPts_.resize(static_cast<size_t>(n)), topC.resize(static_cast<size_t>(n)), botC.resize(static_cast<size_t>(n));
    rowPts(di, c0, c0 + n - 1, pts_.data());
    const float* lt = rowLt(sSlot_[static_cast<size_t>(di)]);
    for (int i = 0; i < n; ++i) {
      const float ft = static_cast<float>(c0 + i) * invN1;
      botPts_[static_cast<size_t>(i)] = P(sT_[static_cast<size_t>(di)], 2.0f * ft - 1.0f, -Hs);
      const Rgba base = palAt(ft, lt[c0 + i]);
      topC[static_cast<size_t>(i)] = shade(base, 0.0f, 0.0f, outT, lt[c0 + i], a);
      botC[static_cast<size_t>(i)] = litColour(base, 0.10f, a);
    }
    strip(pts_.data(), topC.data(), botPts_.data(), botC.data(), n);
  };
  // The newest slice's curve (its visible columns).
  auto takeRidge = [&](int di) {
    const int c0 = ca_[static_cast<size_t>(di)], n = std::max(0, cb_[static_cast<size_t>(di)] - c0 + 1);
    ridge_.resize(static_cast<size_t>(n)), ridgeLt_.resize(static_cast<size_t>(n)), ridgeFt_.resize(static_cast<size_t>(n));
    if (n == 0) return;
    rowPts(di, c0, c0 + n - 1, ridge_.data());
    const float* lt = rowLt(sSlot_[static_cast<size_t>(di)]);
    for (int i = 0; i < n; ++i) ridgeLt_[static_cast<size_t>(i)] = lt[c0 + i], ridgeFt_[static_cast<size_t>(i)] = static_cast<float>(c0 + i) * invN1;
  };
  auto drawRidge = [&] {
    if (ridge_.size() < 2 || ridgeFade <= 0.004f) return;
    // WF.2: the newest curve at a point per device px — the slice's points are 2 px apart, so one more between each
    // pair, on the Catmull-Rom curve through them (ui::catmullRom), its level between its neighbours'.
    {
      static thread_local std::vector<Vec2> fine;
      static thread_local std::vector<float> fineLt, fineFt;
      const size_t m = ridge_.size();
      fine.clear(), fineLt.clear(), fineFt.clear();
      for (size_t i = 0; i + 1 < m; ++i) {
        fine.push_back(ridge_[i]);
        fineLt.push_back(ridgeLt_[i]);
        fineFt.push_back(ridgeFt_[i]);
        fine.push_back(ui::catmullRom(ridge_[i > 0 ? i - 1 : 0], ridge_[i], ridge_[i + 1], ridge_[i + 2 < m ? i + 2 : m - 1], 0.5f));
        fineLt.push_back(0.5f * (ridgeLt_[i] + ridgeLt_[i + 1]));
        fineFt.push_back(0.5f * (ridgeFt_[i] + ridgeFt_[i + 1]));
      }
      fine.push_back(ridge_.back());
      fineLt.push_back(ridgeLt_.back());
      fineFt.push_back(ridgeFt_.back());
      ridge_.swap(fine);
      ridgeLt_.swap(fineLt);
      ridgeFt_.swap(fineFt);
    }
    const int m = static_cast<int>(ridge_.size());
    static thread_local std::vector<Rgba> rc;
    rc.resize(static_cast<size_t>(m));
    if (glow && glowAmt > 0.01f) {
      constexpr float kLayers[3][2] = {{6.0f, 0.05f}, {3.5f, 0.08f}, {2.0f, 0.12f}};
      for (const auto& L : kLayers) {
        for (int i = 0; i < m; ++i) {
          const float lt = ridgeLt_[static_cast<size_t>(i)];
          rc[static_cast<size_t>(i)] = withA(palAt(ridgeFt_[static_cast<size_t>(i)], lt), L[1] * glowAmt * ridgeFade * (0.15f + 0.85f * lt * lt * lt));
        }
        polyline(ridge_.data(), rc.data(), m, std::max(1.0f, lineW * L[0]));
      }
    }
    for (int i = 0; i < m; ++i) {
      const float lt = ridgeLt_[static_cast<size_t>(i)];
      rc[static_cast<size_t>(i)] = withA(brighten(palAt(ridgeFt_[static_cast<size_t>(i)], lt), 0.20f + 0.45f * lt), ridgeFade);
    }
    polyline(ridge_.data(), rc.data(), m, std::max(0.9f, lineW));
  };
  const int newestDi = oldestFirst ? nDrawn - 1 : 0;
  auto shownAt = [&](int di) { return cb_[static_cast<size_t>(di)] >= ca_[static_cast<size_t>(di)]; };
  if (solid && floorFirst) drawFloor();
  if (solid) {
    // A strip between two slices spans the columns either shows; a slice's vertices those of its strips.
    va_.assign(static_cast<size_t>(nDrawn), N), vb_.assign(static_cast<size_t>(nDrawn), -1);
    uint32_t nVtx = 0, nIdx = 0, strips = 0;
    for (int di = 1; di < nDrawn; ++di) {
      const auto d = static_cast<size_t>(di);
      if (!shownAt(di) && !shownAt(di - 1)) continue;
      const int a = std::min(shownAt(di) ? ca_[d] : N, shownAt(di - 1) ? ca_[d - 1] : N);
      const int b = std::max(shownAt(di) ? cb_[d] : -1, shownAt(di - 1) ? cb_[d - 1] : -1);
      va_[d] = std::min(va_[d], a), vb_[d] = std::max(vb_[d], b);
      va_[d - 1] = std::min(va_[d - 1], a), vb_[d - 1] = std::max(vb_[d - 1], b);
      nIdx += 6 * static_cast<uint32_t>(b - a) + 12;
      ++strips;
    }
    for (int di = 0; di < nDrawn; ++di) {
      const auto d = static_cast<size_t>(di);
      if (vb_[d] >= va_[d]) nVtx += static_cast<uint32_t>(vb_[d] - va_[d] + 1);
      if (vb_[d] >= va_[d] || shownAt(di)) sSlot_[d] = ensureCol(sSi_[d], di > 0 ? sSi_[d - 1] : -1, invDTof(di));
    }
    if (shownAt(0)) curtain(0, newestDi == 0 ? 1.0f : -1.0f);
    if (!oldestFirst && shownAt(newestDi)) {
      takeRidge(newestDi);
      drawRidge();
    }
    if (strips > 0) {
      // One mesh: the rows' vertices (shared by the strips either side), then per strip the far wall, the strip, the
      // near wall (the painter's order is the index order).
      nVtx += strips * 8;
      ui::DrawList& dl = p.drawList();
      const ui::DrawList::PrimSpan sp = dl.primReserveSpan(nIdx, nVtx);
      const Vec2 uv = dl.whiteUv();
      const bool plain = p.colour(ui::rgba(1, 2, 3, 255)) == ui::rgba(1, 2, 3, 255) && p.colour(ui::rgba(200, 100, 50, 128)) == ui::rgba(200, 100, 50, 128);
      ui::Vertex* v = sp.v;
      bx_.resize(static_cast<size_t>(N)), by_.resize(static_cast<size_t>(N));
      for (int i = 0; i < N; ++i) {
        const float F = 2.0f * static_cast<float>(i) * invN1 - 1.0f;
        bx_[static_cast<size_t>(i)] = o.x + F * fv.x, by_[static_cast<size_t>(i)] = o.y + F * fv.y;
      }
      vBase_.resize(static_cast<size_t>(nDrawn));
      uint32_t at = sp.base;
      for (int di = 0; di < nDrawn; ++di) {
        const auto d = static_cast<size_t>(di);
        vBase_[d] = at;
        if (vb_[d] < va_[d]) continue;
        const int a = va_[d], n = vb_[d] - a + 1;
        const float* h = rowH(sSlot_[d]) + a;
        const Rgba* col = rowCol(sSlot_[d]) + a;
        const float T = sT_[d];
        const auto alpha = static_cast<uint32_t>(sA_[d] * 255.0f + 0.5f);
        if (affine) {
          const float tx = T * tv.x, ty = T * tv.y, hx = hv.x, hy = hv.y;
          const float *bx = bx_.data() + a, *by = by_.data() + a;
          for (int i = 0; i < n; ++i) v[i] = {{bx[i] + tx + h[i] * hx, by[i] + ty + h[i] * hy}, uv, ui::withAlpha(col[i], alpha)};
        } else {
          for (int i = 0; i < n; ++i) v[i] = {P(T, 2.0f * static_cast<float>(a + i) * invN1 - 1.0f, h[i]), uv, ui::withAlpha(col[i], alpha)};
        }
        if (!plain)
          for (int i = 0; i < n; ++i) v[i].col = p.colour(v[i].col);
        v += n;
        at += static_cast<uint32_t>(n);
      }
      uint32_t* ix = sp.i;
      uint32_t wb = at;
      const float farF = R[6] > 0.0f ? -1.0f : 1.0f;
      const uint32_t* lastIx = nullptr;
      uint32_t lastUn = 0, lastTop = 0, lastBot = 0;
      for (int di = 1; di < nDrawn; ++di) {
        const auto d = static_cast<size_t>(di);
        if (!shownAt(di) && !shownAt(di - 1)) continue;
        const int a = std::min(shownAt(di) ? ca_[d] : N, shownAt(di - 1) ? ca_[d - 1] : N);
        const int b = std::max(shownAt(di) ? cb_[d] : -1, shownAt(di - 1) ? cb_[d - 1] : -1);
        const float *hp = rowH(sSlot_[d - 1]), *hc = rowH(sSlot_[d]), *ltp = rowLt(sSlot_[d - 1]), *ltc = rowLt(sSlot_[d]);
        auto wall = [&](float Fs) {
          const int e = Fs > 0.0f ? N - 1 : 0;
          const float ftE = Fs > 0.0f ? 1.0f : 0.0f;
          const Rgba bPrev = palAt(ftE, ltp[e]), bCur = palAt(ftE, ltc[e]);
          v[0] = {P(sT_[d - 1], Fs, hp[e]), uv, p.colour(shade(bPrev, Fs, 0.0f, 0.0f, ltp[e], sA_[d - 1]))};
          v[1] = {P(sT_[d], Fs, hc[e]), uv, p.colour(shade(bCur, Fs, 0.0f, 0.0f, ltc[e], sA_[d]))};
          v[2] = {P(sT_[d - 1], Fs, -Hs), uv, p.colour(litColour(bPrev, 0.10f, sA_[d - 1]))};
          v[3] = {P(sT_[d], Fs, -Hs), uv, p.colour(litColour(bCur, 0.10f, sA_[d]))};
          ix[0] = wb, ix[1] = wb + 1, ix[2] = wb + 3, ix[3] = wb, ix[4] = wb + 3, ix[5] = wb + 2;
          v += 4, ix += 6, wb += 4;
        };
        wall(farF);
        const uint32_t top = vBase_[d - 1] + static_cast<uint32_t>(a - va_[d - 1]), bot = vBase_[d] + static_cast<uint32_t>(a - va_[d]);
        const auto un = static_cast<uint32_t>(b - a + 1);
        // (The strip before with the same columns: its indices moved on by a row — one add a word, vectorised.)
        const uint32_t cnt = 6 * (un - 1);
        if (lastIx != nullptr && un == lastUn && top - lastTop == bot - lastBot) {
          const uint32_t delta = top - lastTop;
          const uint32_t* src = lastIx;
          for (uint32_t k = 0; k < cnt; ++k) ix[k] = src[k] + delta;
        } else {
          for (uint32_t i = 0; i + 1 < un; ++i) {
            uint32_t* q = ix + 6 * i;
            q[0] = top + i, q[1] = top + i + 1, q[2] = bot + i + 1, q[3] = top + i, q[4] = bot + i + 1, q[5] = bot + i;
          }
        }
        lastIx = ix, lastUn = un, lastTop = top, lastBot = bot;
        ix += cnt;
        wall(-farF);
      }
      verts_ += nVtx;
    }
    if (nDrawn > 1 && shownAt(nDrawn - 1)) curtain(nDrawn - 1, newestDi == nDrawn - 1 ? 1.0f : -1.0f);
    if (oldestFirst && shownAt(newestDi)) {
      takeRidge(newestDi);
      drawRidge();
    }
  } else if (affine) {
    // ---- BR.V: the wireframe from a cache ----
    // A slice's curve on screen is the same every frame but for its place on the time axis and its fade — while the
    // camera, the size and the options stand. Per slice the cache holds the points its strokes need: the curve thinned
    // in screen space (a point is dropped while every point since the last one kept lies within eps px of the chord —
    // a quarter px, more under a thick line — and has its level and colour: flat runs and the floor collapse; the
    // picture is the same but for the fringe of a few px at a peak's tip seen edge-on), each with its mitred normal and
    // colours. A frame writes the strokes' vertices from that (an add and a multiply
    // each, no normals, no palette), in ONE reservation, for the columns inside the clip. It was every point of every
    // drawn slice through ui::gradientPolyline twice (five times with the glow) every frame: see
    // tests/views/test_analyser_zoom.cpp.
    const float tA = std::max(1.0f, lineW * 1.6f), tB = std::max(0.8f, lineW * 0.7f);
    const float eps = std::max(0.25f, 0.05f * tA);
    {
      const std::array<float, kWireKey> key = {static_cast<float>(N), fv.x, fv.y, hv.x, hv.y, eps, static_cast<float>(palGen_)};
      const size_t want = static_cast<size_t>(kMax + 1) * static_cast<size_t>(N);
      if (key != wireKey_ || wp_.size() != want) {
        wireKey_ = key;
        ++wireGen_;
        wp_.resize(want);
      }
    }
    auto ensureWire = [&](int si) {
      const int slot = ensureH(si);
      const auto sl = static_cast<size_t>(slot);
      if (wGen_[sl] == wireGen_ && wAbs_[sl] == hAbs_[sl]) return slot;
      const float *h = rowH(slot), *lt = rowLt(slot);
      WirePt* q = wp_.data() + sl * static_cast<size_t>(N);
      auto X = [&](int i) { return (2.0f * static_cast<float>(i) * invN1 - 1.0f) * fv.x + h[i] * hv.x; };
      auto Y = [&](int i) { return (2.0f * static_cast<float>(i) * invN1 - 1.0f) * fv.y + h[i] * hv.y; };
      // The thinning: from the last point kept, the directions that pass within eps of every point since (a cone, narrowed
      // by each point's two tangents); the first point outside it ends the chord at the point before. So does a point
      // whose level or colour has moved from the kept point's: a stroke's colours run straight between its points (a
      // slice seen from above is a straight line whose colours are the whole picture).
      constexpr float kLevelStep = 0.02f;
      constexpr int kColourStep = 10;
      auto far = [](Rgba a, Rgba b) {
        const int dr = static_cast<int>(ui::redOf(a)) - static_cast<int>(ui::redOf(b)), dg = static_cast<int>(ui::greenOf(a)) - static_cast<int>(ui::greenOf(b)),
                  db = static_cast<int>(ui::blueOf(a)) - static_cast<int>(ui::blueOf(b));
        return std::abs(dr) > kColourStep || std::abs(dg) > kColourStep || std::abs(db) > kColourStep;
      };
      uint32_t m = 0;
      auto keep = [&](int i) {
        q[m].x = X(i), q[m].y = Y(i), q[m].col = static_cast<uint32_t>(i);
        q[m].base = palAt(static_cast<float>(i) * invN1, lt[i]);
        ++m;
      };
      keep(0);
      float ax = q[0].x, ay = q[0].y, lox = 0, loy = 0, hix = 0, hiy = 0, px = ax, py = ay, al = lt[0];
      Rgba ac = q[0].base;
      int anchor = 0;
      bool bounded = false;  // (a point further than eps from the kept one came: the cone has its bounds)
      float reach = 0.0f;    // the furthest the run has been from the kept point (a curve that turns back ends the chord)
      const float e2 = eps * eps;
      for (int i = 1; i < N; ++i) {
        const float x = X(i), y = Y(i);
        float vx = x - ax, vy = y - ay;
        if (i > anchor + 1) {
          const bool outside = bounded && (lox * vy - loy * vx < 0.0f || vx * hiy - vy * hix < 0.0f || vx * (lox + hix) + vy * (loy + hiy) < 0.0f);
          const float back = reach - eps;
          if (outside || (back > 0.0f && vx * vx + vy * vy < back * back) || std::fabs(lt[i] - al) > kLevelStep || far(palAt(static_cast<float>(i) * invN1, lt[i]), ac)) {
            keep(i - 1);
            anchor = i - 1;
            ax = px, ay = py, al = lt[anchor], ac = q[m - 1].base;
            vx = x - ax, vy = y - ay;
            bounded = false;
            reach = 0.0f;
          }
        }
        const float d2 = vx * vx + vy * vy;
        if (d2 > reach * reach) reach = std::sqrt(d2);
        if (d2 > e2) {
          const float s = std::sqrt(d2 - e2);
          const float tlx = vx * s + vy * eps, tly = vy * s - vx * eps, thx = vx * s - vy * eps, thy = vy * s + vx * eps;
          if (!bounded) {
            lox = tlx, loy = tly, hix = thx, hiy = thy;
            bounded = true;
          } else {
            if (lox * tly - loy * tlx > 0.0f) lox = tlx, loy = tly;
            if (thx * hiy - thy * hix > 0.0f) hix = thx, hiy = thy;
          }
        }
        px = x, py = y;
      }
      keep(N - 1);
      // The mitres (ui::gradientPolyline's) and the colours.
      auto segNormal = [&](uint32_t i, float& nx, float& ny) {
        const float dx = q[i + 1].x - q[i].x, dy = q[i + 1].y - q[i].y;
        const float len = std::sqrt(dx * dx + dy * dy);
        if (len > 1e-6f) nx = -dy / len, ny = dx / len;
        else nx = 0.0f, ny = 1.0f;
      };
      float pnx = 0.0f, pny = 1.0f;
      segNormal(0, pnx, pny);
      for (uint32_t i = 0; i < m; ++i) {
        float nnx = pnx, nny = pny;
        if (i + 1 < m) segNormal(i, nnx, nny);
        float mx = 0.5f * (pnx + nnx), my = 0.5f * (pny + nny);
        const float m2 = mx * mx + my * my;
        if (m2 > 1e-6f) {
          const float sc = std::min(1.0f / m2, 2.0f / std::sqrt(m2));
          mx *= sc, my *= sc;
        } else {
          mx = pnx, my = pny;
        }
        pnx = nnx, pny = nny;
        const float l = lt[q[i].col];
        q[i].mx = mx, q[i].my = my;
        q[i].core = brighten(q[i].base, 0.30f + 0.40f * l);
        q[i].glow = 0.15f + 0.85f * l * l * l;
      }
      wN_[sl] = m, wGen_[sl] = wireGen_, wAbs_[sl] = hAbs_[sl];
      ++wireBuilds_;
      return slot;
    };
    // What a frame draws: per slice the kept points around its visible columns, its strokes (the glow's three under
    // the newest fifth).
    const bool glowOn = glow && glowAmt > 0.01f;
    const int glowFrom = nSlices - std::max(1, nSlices / 5);
    wK0_.assign(static_cast<size_t>(nDrawn), 0), wK1_.assign(static_cast<size_t>(nDrawn), -1);
    uint32_t nVtx = 0, nIdx = 0;
    wirePoints_ = 0, wireSource_ = 0;
    for (int di = 0; di < nDrawn; ++di) {
      const auto d = static_cast<size_t>(di);
      const int c0 = ca_[d], c1 = cb_[d];
      if (c1 - c0 + 1 < 2) continue;
      sSlot_[d] = ensureWire(sSi_[d]);
      const WirePt* q = wp_.data() + static_cast<size_t>(sSlot_[d]) * static_cast<size_t>(N);
      const int m = static_cast<int>(wN_[static_cast<size_t>(sSlot_[d])]);
      // The last point kept at or before the first visible column … the first at or after the last.
      const WirePt* a = std::upper_bound(q, q + m, static_cast<uint32_t>(c0), [](uint32_t c, const WirePt& w) { return c < w.col; });
      const WirePt* b = std::lower_bound(q, q + m, static_cast<uint32_t>(c1), [](const WirePt& w, uint32_t c) { return w.col < c; });
      const int k0 = std::max(0, static_cast<int>(a - q) - 1), k1 = std::min(m - 1, static_cast<int>(b - q));
      if (k1 - k0 + 1 < 2) continue;
      wK0_[d] = k0, wK1_[d] = k1;
      const auto pts = static_cast<uint32_t>(k1 - k0 + 1);
      const uint32_t strokes = 2u + (glowOn && sSi_[d] >= glowFrom ? 3u : 0u);
      nVtx += 4u * pts * strokes;
      nIdx += 18u * (pts - 1u) * strokes;
      wirePoints_ += pts;
      wireSource_ += static_cast<uint32_t>(c1 - c0 + 1);
    }
    if (nVtx > 0) {
      ui::DrawList& dl = p.drawList();
      const ui::DrawList::PrimSpan sp = dl.primReserveSpan(nIdx, nVtx);
      const Vec2 uv = dl.whiteUv();
      const bool plain = p.colour(ui::rgba(1, 2, 3, 255)) == ui::rgba(1, 2, 3, 255) && p.colour(ui::rgba(200, 100, 50, 128)) == ui::rgba(200, 100, 50, 128);
      ui::Vertex* v = sp.v;
      uint32_t* ix = sp.i;
      uint32_t at = sp.base;
      // One stroke (ui::gradientPolyline's ribbon: a solid core thick − 1 px wide, a 1 px fringe to alpha 0 either side).
      auto stroke = [&](const WirePt* q, uint32_t n, float bx, float by, float thick, auto&& colourOf) {
        const float inner = std::max(0.0f, (thick - 1.0f) * 0.5f), outer = inner + 1.0f;
        for (uint32_t k = 0; k < n; ++k) {
          const WirePt& w = q[k];
          Rgba c = colourOf(w);
          if (!plain) c = p.colour(c);
          const Rgba c0 = c & 0x00FFFFFFu;
          const float x = bx + w.x, y = by + w.y;
          v[0] = {{x + w.mx * outer, y + w.my * outer}, uv, c0};
          v[1] = {{x + w.mx * inner, y + w.my * inner}, uv, c};
          v[2] = {{x - w.mx * inner, y - w.my * inner}, uv, c};
          v[3] = {{x - w.mx * outer, y - w.my * outer}, uv, c0};
          v += 4;
        }
        for (uint32_t k = 0; k + 1 < n; ++k) {
          const uint32_t a = at + k * 4, b = a + 4;
          for (uint32_t j = 0; j < 3; ++j) {
            ix[0] = a + j, ix[1] = b + j, ix[2] = b + j + 1, ix[3] = a + j, ix[4] = b + j + 1, ix[5] = a + j + 1;
            ix += 6;
          }
        }
        at += 4 * n;
      };
      for (int di = 0; di < nDrawn; ++di) {
        const auto d = static_cast<size_t>(di);
        if (wK1_[d] < wK0_[d]) continue;
        const WirePt* q = wp_.data() + static_cast<size_t>(sSlot_[d]) * static_cast<size_t>(N) + wK0_[d];
        const auto n = static_cast<uint32_t>(wK1_[d] - wK0_[d] + 1);
        const float alpha = sA_[d], T = sT_[d];
        const float bx = o.x + T * tv.x, by = o.y + T * tv.y;
        // (The alphas as the strokes had them: the slice's fade rounded to a byte, the glow's scaled by it again.)
        const float aS = static_cast<float>(static_cast<uint32_t>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f + 0.5f));
        if (glowOn && sSi_[d] >= glowFrom) {
          constexpr float kLayers[3][2] = {{6.0f, 0.045f}, {3.5f, 0.070f}, {2.0f, 0.110f}};
          for (const auto& L : kLayers) {
            const float g = L[1] * glowAmt * alpha;
            stroke(q, n, bx, by, std::max(1.0f, lineW * L[0]),
                   [&](const WirePt& w) { return ui::withAlpha(w.base, static_cast<uint32_t>(std::clamp(g * w.glow, 0.0f, 1.0f) * aS + 0.5f)); });
          }
        }
        const auto aA = static_cast<uint32_t>(aS), aB = static_cast<uint32_t>(aS * std::min(1.0f, tB) + 0.5f);
        stroke(q, n, bx, by, tA, [&](const WirePt& w) { return ui::withAlpha(w.base, aA); });
        stroke(q, n, bx, by, tB, [&](const WirePt& w) { return ui::withAlpha(w.core, aB); });
      }
      verts_ += nVtx;
    }
  } else {
    // (Under perspective a slice's curve on screen changes as it moves back: every point, every frame.)
    static thread_local std::vector<Rgba> gc, core;
    for (int di = 0; di < nDrawn; ++di) {
      const auto d = static_cast<size_t>(di);
      const int c0 = ca_[d], n = cb_[d] - c0 + 1;
      if (n < 2) continue;
      const int si = sSi_[d];
      sSlot_[d] = ensureH(si);
      const float* lt = rowLt(sSlot_[d]) + c0;
      const float alpha = sA_[d];
      pts_.resize(static_cast<size_t>(n)), cols_.resize(static_cast<size_t>(n)), gc.resize(static_cast<size_t>(n)), core.resize(static_cast<size_t>(n));
      rowPts(di, c0, c0 + n - 1, pts_.data());
      for (int i = 0; i < n; ++i) cols_[static_cast<size_t>(i)] = withA(palAt(static_cast<float>(c0 + i) * invN1, lt[i]), alpha);
      if (glow && glowAmt > 0.01f && si >= nSlices - std::max(1, nSlices / 5)) {
        constexpr float kLayers[3][2] = {{6.0f, 0.045f}, {3.5f, 0.070f}, {2.0f, 0.110f}};
        for (const auto& L : kLayers) {
          for (int i = 0; i < n; ++i)
            gc[static_cast<size_t>(i)] = withA(cols_[static_cast<size_t>(i)], L[1] * glowAmt * (0.15f + 0.85f * lt[i] * lt[i] * lt[i]) * alpha);
          polyline(pts_.data(), gc.data(), n, std::max(1.0f, lineW * L[0]));
        }
      }
      polyline(pts_.data(), cols_.data(), n, std::max(1.0f, lineW * 1.6f));
      for (int i = 0; i < n; ++i) core[static_cast<size_t>(i)] = brighten(cols_[static_cast<size_t>(i)], 0.30f + 0.40f * lt[i]);
      polyline(pts_.data(), core.data(), n, std::max(0.8f, lineW * 0.7f));
    }
  }
  if (solid && !floorFirst) drawFloor();
  // ---- overlay ----
  const float timeVis = std::sqrt(R[2] * R[2] + R[5] * R[5]), freqVis = std::sqrt(R[0] * R[0] + R[3] * R[3]);
  const float levelVis = std::sqrt(R[1] * R[1] + R[4] * R[4]);
  auto world = [&](Vec2 d) { return tf.unmap(d); };
  if (opts_.on(wCage)) {
    const float a = 90.0f * timeVis * freqVis;
    if (a > 6.0f) {
      const Rgba col = ui::rgba(150, 160, 185, static_cast<uint8_t>(std::min(255.0f, a)));
      Vec2 c[8];
      for (int i = 0; i < 8; ++i) c[i] = world(P((i & 1) ? 1.0f : -1.0f, (i & 4) ? 1.0f : -1.0f, (i & 2) ? Hs : -Hs));
      static const int kEdges[12][2] = {{0, 1}, {2, 3}, {4, 5}, {6, 7}, {0, 2}, {1, 3}, {4, 6}, {5, 7}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
      for (const auto& e : kEdges) p.line(c[e[0]], c[e[1]], 0.5f, col);
    }
  }
  const dsp::FreqAxis axis(st_.config.scale, dsp::WaterfallAnalyzer::kFMin, dsp::WaterfallAnalyzer::kFMax);
  // VZ.9: labels collide with nothing (the chips, the dB scale, each other) and stay inside the plot.
  LabelGuard guard;
  reserveChips(guard);
  if (chipsShown())
    for (int i = 0; i < 4; ++i) {
      const Rect c = snapChip(i);
      guard.reserve({c.x0 - 2.0f, c.y0 - 2.0f, c.x1 + 2.0f, c.y1 + 2.0f});
    }
  auto labelAt = [&](Vec2 at, const char* s, Rgba col, float align) {
    const Rect b = labelBox(p, at, s, 5.0f, align);
    if (guard.place({b.x0 - 1.0f, b.y0, b.x1 + 1.0f, b.y1}, plotW)) p.textAligned(at, s, 5.0f, col, align);
  };
  // The level scale first (it wins a collision): on the newest slice's rules, or, edge-on to the frequency axis (SIDE:
  // time across, level up), down the plot's right edge.
  if (labels && opts_.on(wGrid) && levelVis > 0.3f) {
    const Rgba lc = ui::mulAlpha(kGridLabel, std::min(1.0f, levelVis));
    for (float db = std::ceil(floorDb / 12.0f) * 12.0f; db <= ceilDb; db += 12.0f) {
      const float H = (2.0f * levelT(db) - 1.0f) * Hs;
      const Vec2 r = world(P(1.0f, 1.0f, H));
      char lbl[12];
      std::snprintf(lbl, sizeof lbl, "%.0f", db);
      if (freqVis > 0.3f) labelAt({r.x - 2.0f, r.y - 3.0f}, lbl, lc, 1.0f);
      else labelAt({plotW.x1 - 2.0f, r.y}, lbl, lc, 1.0f);
    }
  }
  if (opts_.on(wGrid) && freqVis > 0.05f) {
    dsp::FreqGridLine grid[16];
    const int ng = dsp::freqGridLines(st_.config.scale, dsp::WaterfallAnalyzer::kFMin, dsp::WaterfallAnalyzer::kFMax, grid, 16);
    const Rgba gc = ui::mulAlpha(kGrid, freqVis), lc = ui::mulAlpha(kGridLabel, freqVis);
    for (int i = 0; i < ng; ++i) {
      const float F = 2.0f * axis.unit(grid[i].hz) - 1.0f;
      const Vec2 bot = world(P(1.0f, F, -Hs)), top = world(P(1.0f, F, Hs));
      p.line(bot, top, 0.5f, gc);
      if (labels) labelAt({bot.x + 1.5f, bot.y - 4.0f}, grid[i].label, lc, 0.0f);
    }
    for (float db = std::ceil(floorDb / 12.0f) * 12.0f; db <= ceilDb; db += 12.0f) {
      const float H = (2.0f * levelT(db) - 1.0f) * Hs;
      p.line(world(P(1.0f, -1.0f, H)), world(P(1.0f, 1.0f, H)), 0.5f, gc);
    }
  }
  // TOP (the level only as colour): a colour legend, floor to ceiling, top right under the chips.
  if (labels && levelVis < 0.3f && opts_.on(wLabels)) {
    const float x1 = plotW.x1 - 4.0f, x0 = x1 - 60.0f, y0 = kChipY1 + 12.0f, y1 = y0 + 4.0f;
    constexpr int kSteps = 30;
    for (int i = 0; i < kSteps; ++i) {
      const float u0 = static_cast<float>(i) / kSteps, u1 = static_cast<float>(i + 1) / kSteps;
      p.roundedRect({x0 + u0 * (x1 - x0), y0, x0 + u1 * (x1 - x0), y1}, 0.0f, palAt(0.5f, levelT(floorDb + 0.5f * (u0 + u1) * (ceilDb - floorDb))));
    }
    char lo[12], hi[12];
    std::snprintf(lo, sizeof lo, "%.0f", floorDb);
    std::snprintf(hi, sizeof hi, "%.0f dB", ceilDb);
    guard.reserve({x0 - 1.0f, y0 - 1.0f, x1 + 1.0f, y1 + 1.0f});
    labelAt({x0, y1 + 4.5f}, lo, kGridLabel, 0.0f);
    labelAt({x1, y1 + 4.5f}, hi, kGridLabel, 1.0f);
  }
  if (labels && opts_.on(wLabels)) {
    const float ta = 0.75f * timeVis * timeVis;
    if (ta > 0.03f) {
      const float total = static_cast<float>(nSlices) * static_cast<float>(st_.pitch) / static_cast<float>(std::max(1.0, rate_));
      double stepS = 1.0;
      while (total / stepS > 8.0) stepS *= 2.0;
      while (total / stepS < 3.0 && stepS > 0.05) stepS *= 0.5;
      for (double t = stepS; t < total; t += stepS) {
        const Vec2 a0 = world(P(1.0f - 2.0f * static_cast<float>(t / total), -1.0f, -Hs));
        if (!inside(plotW, a0)) continue;
        char lbl[16];
        std::snprintf(lbl, sizeof lbl, "-%.2gs", t);
        labelAt({a0.x + 1.5f, a0.y - 3.0f}, lbl, ui::rgba(190, 195, 210, static_cast<uint8_t>(255.0f * ta)), 0.0f);
      }
    }
  }
}

}  // namespace

std::unique_ptr<MetaFace> makeWaterfallFace(const meta::Type& t) { return std::make_unique<WaterfallFace>(t); }

bool waterfallShown(const MetaFace& f, WaterfallShown& out) {
  const auto* w = dynamic_cast<const WaterfallFace*>(&f);
  if (w == nullptr) return false;
  out.acquired = w->acquiredForTest();
  out.frozen = w->frozenForTest();
  const cam3d::Pose& q = w->pose();
  out.yaw = q.yaw, out.pitch = q.pitch, out.roll = q.roll, out.zoom = q.zoom;
  out.slices = w->heldSlices();
  out.newestMaxDb = w->newestMaxDb();
  out.vertices = w->lastVertices();
  out.sliceBuilds = w->sliceBuilds();
  out.wireBuilds = w->wireBuilds();
  out.wirePoints = w->wirePoints();
  out.wireSourcePoints = w->wireSourcePoints();
  out.heightBuilds = w->heightBuilds();
  out.config = w->configForTest();
  return true;
}

bool waterfallTestControl(MetaFace& f, std::string_view key, double value) {
  auto* w = dynamic_cast<WaterfallFace*>(&f);
  if (w == nullptr) return false;
  if (key == "freeze") w->setFrozenForTest(value != 0.0);
  else if (key == "sheet") w->setSheetForTest(value != 0.0);
  else if (key == "view") w->snapForTest(static_cast<int>(value));
  else w->setOptionForTest(key, value);
  return true;
}

dsp::WaterfallConfig waterfallRequest(const meta::DataValue* data) {
  const meta::Type* t = meta::findType("waterfall");
  if (t == nullptr) return {};
  std::unique_ptr<MetaFace> f = makeFace(*t);
  auto* w = f ? dynamic_cast<WaterfallFace*>(f.get()) : nullptr;
  return w != nullptr ? w->configFor(data) : dsp::WaterfallConfig{};
}

}  // namespace pq::views
