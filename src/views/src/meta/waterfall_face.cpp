// The Waterfall face (VZ.7; docs/plans/VZ.md "VZ.7"), ported from PQ Meter (pq meter/src/modules/waterfall.cpp: draw,
// rebuildPalette, liveFrame; its options and look) into the analyser frame (analyser_face.h). Frequency × level × time:
// from the front (yaw 0) the newest curve exactly as the Spectrum draws it; turned, the history recedes as a terrain.
//
//   the terrain  (VS.0) every slice held within the span, drawn on the GPU (ui::Terrain, pq/ui/terrain.h): a slice is
//                uploaded once, this face only says which rows there are and from where they are seen. Each slice is
//                placed by ITS OWN STAMP in the stream against the scroll position (scroll.h), so a slice that arrives
//                shifts, rescales or swaps nothing on screen. Solid: lit by a fixed key light, loud areas blending toward
//                emissive (glow), side walls, end faces and a translucent floor close the volume; the leading edge glows,
//                faded out as the terrain turns edge-on (where the painter's order flips). Wireframe: every 4th slice's
//                curve, the newest fifth glowing. A painter without textures (no GPU) draws the overlay alone.
//   the front edge  always the live curve, eased toward the analysis (~90 Hz) every displayed frame; a slice emerges
//                from it, becoming its own over one slice pitch.
//   colour       a 64 × 64 (frequency × level) table: Heat-map (level through the colormap; Custom: stops in dB on a
//                ui::LevelAxis, VZ.2), Colormap (frequency), Blend, Spectral, Heat, Solid; saturation, hue rotate.
//   overlay      the cage, the frequency grid and dB rules at the newest slice, time labels (the box is the whole span,
//                history fills it from the front), faded by how visible each axis is.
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
#include "pq/ui/terrain.h"
#include "pq/ui/theme.h"
#include "scroll.h"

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
Rgba scaleRgb(Rgba c, float k) noexcept {
  auto ch = [&](uint32_t v) { return static_cast<uint8_t>(std::clamp(static_cast<float>(v) * k, 0.0f, 255.0f)); };
  return ui::rgba(ch(ui::redOf(c)), ch(ui::greenOf(c)), ch(ui::blueOf(c)), static_cast<uint8_t>(ui::alphaOf(c)));
}

class WaterfallFace final : public AnalyserFace {
public:
  static constexpr float kW = 320.0f, kH = 190.0f;
  static constexpr uint32_t kP = dsp::WaterfallAnalyzer::kPoints, kHeld = dsp::WaterfallAnalyzer::kHeldSlices, kSlots = ui::kTerrainSlots;
  static_assert(kP == ui::kTerrainCols && kHeld < kSlots);
  explicit WaterfallFace(const meta::Type& t) : AnalyserFace(t, kW, kH, kWfOpts) {}

  // Tests.
  const cam3d::Pose& pose() const noexcept { return orbit_.pose; }
  size_t heldSlices() const noexcept { return static_cast<size_t>(end_ - begin_); }
  float newestMaxDb() const noexcept {
    if (end_ == begin_ || ring_.empty()) return -140.0f;
    const float* s = ring_.data() + static_cast<size_t>((end_ - 1) % kSlots) * kP;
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
  size_t rowsDrawn() const noexcept { return trows_.size(); }
  const std::vector<ui::TerrainRow>& terrainRowsForTest() const noexcept { return trows_; }
  uint64_t renders() const noexcept { return terrain_.renders(); }
  uint64_t slicesUploaded() const noexcept { return terrain_.slicesUploaded(); }
  double position() const noexcept { return scroll_.pos(); }

  void attach(FaceHost* host) override { scroll_.attach(host); }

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
    begin_ = end_ = uploaded_ = 0;
    gen_ = ~0u;
    liveValid_ = false;
    scroll_.reset();
  }
  void hidden() override { terrain_.release(); }  // (the ring keeps the slices: uploaded again when it is painted)

  // ---- reading: the new slices into the face's ring, the live curve ----
  bool readFeed(devices::SpectrumFeed& f, bool& settled) override {
    const uint64_t seq = f.waterfallRead(seq_, st_, live_, settled);
    if (seq == seq_) return false;
    seq_ = seq;
    rate_ = f.config().sampleRate;
    if (st_.generation != gen_) {  // another analysis (or the first look): read what it holds
      gen_ = st_.generation;
      begin_ = end_ = uploaded_ = st_.slices > kHeld ? st_.slices - kHeld : 0;
      liveValid_ = false;
      scroll_.reset();
    }
    if (ring_.empty()) ring_.assign(static_cast<size_t>(kSlots) * kP, -140.0f);
    uint64_t s = std::max(end_, st_.slices > kHeld ? st_.slices - kHeld : 0);
    if (s > end_) begin_ = uploaded_ = end_ = s;  // (not read for a while: what lies between is gone)
    while (s < st_.slices) {
      const auto slot = static_cast<uint32_t>(s % kSlots);
      const auto n = static_cast<uint32_t>(std::min<uint64_t>(st_.slices - s, kSlots - slot));
      const uint32_t got = f.waterfallSlices(s, n, ring_.data() + static_cast<size_t>(slot) * kP, at_.data() + slot);
      if (got == 0) break;
      s += got;
    }
    end_ = s;
    begin_ = std::max(begin_, end_ > kSlots ? end_ - kSlots : 0);
    return true;
  }
  // The leading edge eases toward the live curve (PQ liveFrame); the camera's snap eases.
  bool animate(float dt, bool fresh) override {
    bool moving = orbit_.tick(dt);
    if (seq_ != 0 && scroll_.step(clockNow(), st_.position, rate_)) moving = true;
    if (live_.size() == kP) {
      if (fresh || !liveValid_) {
        edge_.assign(live_.begin(), live_.end());
        liveValid_ = edgeMoved_ = true;
      } else {
        const float hopMs = 1000.0f * static_cast<float>(st_.pitch) / static_cast<float>(std::max(1.0, rate_));
        const float easeMs = std::clamp(0.6f * std::min(hopMs, 11.0f), 4.0f,
                                        std::max(4.0f, 0.5f * std::min(st_.config.attackMs, st_.config.releaseMs)));
        const float a = 1.0f - std::exp(-dt / (easeMs * 0.001f));
        for (uint32_t i = 0; i < kP; ++i) {
          const float d = live_[i] - edge_[i];
          edge_[i] += d * a;
          if (d != 0.0f) edgeMoved_ = true;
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
  void buildRows(bool newestLast, bool solid);

  cam3d::Orbit orbit_;
  cam3d::Pose lastPose_{-999.0f};
  float pxW_ = 1.0f, pxH_ = 1.0f;
  devices::WaterfallState st_;
  std::vector<float> live_, edge_, ring_;
  std::array<double, kSlots> at_{};  // per ring slot: the newest audio its slice heard (stream samples)
  bool liveValid_ = false, edgeMoved_ = false;
  uint64_t seq_ = 0, begin_ = 0, end_ = 0;  // the slices [begin_, end_) are in ring_ (slice s in slot s % kSlots) …
  uint64_t uploaded_ = 0;                   // … and those under this in the terrain's texture
  uint32_t gen_ = ~0u;
  double rate_ = 48000.0;
  ScrollPosition scroll_;
  ui::Terrain terrain_;
  std::vector<ui::TerrainRow> trows_;
  // The palette and its key.
  std::vector<Rgba> pal_;
  static constexpr size_t kPalKey = 12 + (wColCurve - wColS1 + 1);
  std::array<double, kPalKey> palKey_{};
  ui::Gradient custom_;
  bool palMoved_ = true;
};

void WaterfallFace::rebuildPalette() {
  constexpr int kPalF = 64, kPalL = 64;
  // (A fixed array, compared in place: no allocation per paint; L11.)
  std::array<double, kPalKey> key = {opts_[wColour], opts_[wMap], opts_[wBase], opts_[wS2], opts_[wS3], opts_[wS4], opts_[wS5],
                                     opts_[wFloor], opts_[wCeil], opts_[wGamma], opts_[wSat], opts_[wHue]};
  for (uint32_t i = wColS1; i <= wColCurve; ++i) key[12 + (i - wColS1)] = opts_[i];
  if (key == palKey_ && pal_.size() == static_cast<size_t>(kPalF) * kPalL) return;
  palKey_ = key;
  palMoved_ = true;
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

// The rows of this frame (PQ Meter's Waterfall::draw): the front edge, then every slice in the span the scroll has reached,
// each at its own time; nothing about a row depends on how many there are. Newest first, reversed when the oldest is
// drawn first.
void WaterfallFace::buildRows(bool newestLast, bool solid) {
  const double span = std::max(1.0, static_cast<double>(st_.config.spanSec) * rate_), pitch = std::max(1.0, static_cast<double>(st_.pitch));
  auto slot = [](uint64_t s) { return static_cast<float>(s % kSlots); };
  auto at = [this](uint64_t s) { return at_[static_cast<size_t>(s % kSlots)]; };
  uint64_t first = end_ - 1;  // the newest slice the scroll has reached
  const double pos = scroll_.valid() ? scroll_.pos() : at(first);
  while (first > begin_ && at(first) > pos) --first;
  const float front = liveValid_ ? static_cast<float>(ui::kTerrainLiveSlot) : slot(first);
  {
    // The front edge's slope: against the surface one pitch back.
    uint64_t j = first;
    while (j > begin_ && pos - at(j) < pitch) --j;
    const uint64_t k = std::min(j + 1, first);
    const double a = at(j), b = at(k);
    const float m = b > a ? static_cast<float>(std::clamp((pos - pitch - a) / (b - a), 0.0, 1.0)) : 0.0f;
    trows_.push_back({front, front, 0.0f, 1.0f, slot(j), slot(k), m, static_cast<float>(span / (2.0 * pitch))});
  }
  const uint64_t step = solid ? 1 : 4;  // (wireframe: every slice's line would merge into a sheet)
  for (uint64_t s = first + 1; s-- > begin_ && trows_.size() < ui::kTerrainMaxRows;) {
    const double age = (pos - at(s)) / span;
    if (age < 0.0) continue;
    const uint64_t ref = s > begin_ ? s - 1 : s;
    const double dAge = (at(s) - at(ref)) / span;
    if (age <= 1.0) {
      if (s % step != 0) continue;
      const auto own = static_cast<float>(std::clamp((pos - at(s)) / pitch, 0.0, 1.0));
      trows_.push_back({slot(s), front, 1.0f - own, static_cast<float>(1.0 - 2.0 * age), slot(ref), slot(ref), 0.0f,
                        dAge > 0.0 ? static_cast<float>(0.5 / dAge) : 0.0f});
      continue;
    }
    if (solid && s < first) {  // past the back face: the surface cut exactly there
      const double next = (pos - at(s + 1)) / span, d = std::max(1e-9, age - next);
      const auto m = static_cast<float>(std::clamp((age - 1.0) / d, 1e-3, 1.0));
      trows_.push_back({slot(s), slot(s + 1), m, -1.0f, slot(s), slot(s), 0.0f, static_cast<float>(0.5 / d) / m});
    }
    break;
  }
  if (newestLast) std::reverse(trows_.begin(), trows_.end());
}

void WaterfallFace::paintScene(ui::FacePainter& p, const ui::Theme& /*th*/, bool labels) {
  using namespace ui::signal_theme;
  // The pose follows the data unless the camera is moving (an undo or a sheet row moves it).
  if (const cam3d::Pose q = poseOpts(); !orbit_.dragging() && !orbit_.snapping() && !(q == lastPose_)) {
    orbit_.pose = q;
    lastPose_ = q;
  }
  trows_.clear();
  if (end_ == begin_ || ring_.empty()) {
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
  const bool solid = opts_.on(wSolid), oldestFirst = R[8] >= 0.0f, floorFirst = R[7] >= 0.0f;
  const float Hs = static_cast<float>(opts_[wHeight]);
  auto drawFloor = [&] {
    const Vec2 q[4] = {P(-1, -1, -Hs), P(-1, 1, -Hs), P(1, 1, -Hs), P(1, -1, -Hs)};
    const Rgba fc = withA(scaleRgb(palAt(0.5f, 0.12f), 0.6f), 0.5f);
    const Rgba c4[4] = {fc, fc, fc, fc};
    const uint32_t idx[6] = {0, 1, 2, 0, 2, 3};
    p.meshDevice(q, c4, idx);
  };
  buildRows(oldestFirst, solid);
  if (solid && floorFirst) drawFloor();
  // ---- the terrain ----
  // Its picture covers the part of the well that is on the target, in whole px (zoomed in on the canvas the well is
  // larger than the window). A ghost pass has no values of its own to show here.
  const Rect area = deviceRect(p, well());
  const Rect shown{std::floor(std::max(area.x0, 0.0f)), std::floor(std::max(area.y0, 0.0f)),
                   std::ceil(std::min(area.x1, static_cast<float>(p.drawList().targetWidth()))),
                   std::ceil(std::min(area.y1, static_cast<float>(p.drawList().targetHeight())))};
  if (shown.x1 > shown.x0 && shown.y1 > shown.y0 && !p.ghost() && p.images() != nullptr) {
    if (terrain_.attach(p.images())) {
      uploaded_ = begin_;
      edgeMoved_ = palMoved_ = true;
    }
    for (uint64_t s = std::max(uploaded_, begin_); s < end_;) {  // (runs of the ring: one or two)
      const auto slot = static_cast<uint32_t>(s % kSlots);
      const auto n = static_cast<uint32_t>(std::min<uint64_t>(end_ - s, kSlots - slot));
      terrain_.setLevels(slot, {ring_.data() + static_cast<size_t>(slot) * kP, static_cast<size_t>(n) * kP});
      s += n;
    }
    uploaded_ = end_;
    if (liveValid_ && edgeMoved_) terrain_.setLevels(ui::kTerrainLiveSlot, edge_);
    if (palMoved_) terrain_.setPalette(pal_);
    edgeMoved_ = palMoved_ = false;
    ui::TerrainView v;
    std::copy_n(R, 9, v.R);
    v.sx = proj.sx, v.sy = proj.sy, v.cx = proj.cx - shown.x0, v.cy = proj.cy - shown.y0;
    v.perspK = proj.perspK;
    v.floorDb = floorDb, v.invRange = invRange, v.gamma = gamma;
    v.height = Hs;
    const bool glow = opts_.on(wGlow);
    const float glowAmt = static_cast<float>(opts_[wGlowAmt]);
    v.shading = static_cast<float>(opts_[wShade]);
    v.emissive = 1.0f + (glow ? 0.5f * glowAmt : 0.0f);
    v.timeFade = static_cast<float>(opts_[wFade]);
    const float edgeOn = std::clamp(std::fabs(R[8]) / 0.2f, 0.0f, 1.0f);
    v.edgeFade = edgeOn * edgeOn * (3.0f - 2.0f * edgeOn);
    v.solid = solid;
    v.newestLast = oldestFirst;
    ui::TerrainLine l;
    const float lw = static_cast<float>(opts_[wLine]) * tf.scale * 0.5f, ga = glow && glowAmt > 0.01f ? glowAmt : 0.0f;
    l.widthPx = lw;
    if (solid) {
      l.corePx = 0.5f * std::max(0.9f, lw);
      l.bright0 = 0.20f, l.bright1 = 0.45f;
      l.glow[0] = 0.05f * ga, l.glow[1] = 0.08f * ga, l.glow[2] = 0.12f * ga;
    } else {
      l.halfPx = 0.5f * std::max(1.0f, 1.6f * lw);
      l.corePx = 0.5f * std::max(0.8f, 0.7f * lw);
      l.bright0 = 0.30f, l.bright1 = 0.40f;
      l.glow[0] = 0.045f * ga, l.glow[1] = 0.070f * ga, l.glow[2] = 0.110f * ga;
      l.glowMaxAge = 0.2f;
    }
    if (terrain_.render(static_cast<uint32_t>(shown.x1 - shown.x0), static_cast<uint32_t>(shown.y1 - shown.y0), trows_, v, l))
      terrain_.draw(p.drawList(), shown.x0, shown.y0, ui::alphaOf(p.colour(ui::rgba(255, 255, 255))));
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
      const float total = std::max(0.1f, st_.config.spanSec);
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
  out.rows = w->rowsDrawn();
  out.renders = w->renders();
  out.slicesUploaded = w->slicesUploaded();
  out.position = w->position();
  out.config = w->configForTest();
  return true;
}

std::vector<ui::TerrainRow> waterfallRows(const MetaFace& f) {
  const auto* w = dynamic_cast<const WaterfallFace*>(&f);
  return w != nullptr ? w->terrainRowsForTest() : std::vector<ui::TerrainRow>{};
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
