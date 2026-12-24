// The shell's control bar (T3.7): tempo, time signature, position, transport, loop, grid display.

#include <algorithm>
#include <array>
#include <cassert>
#include <charconv>
#include <chrono>
#include <cmath>
#include <cstdio>

#include "../common/grid_menu.h"
#include "../common/paint.h"
#include "pq/document/commands.h"
#include "pq/document/edit_notes.h"
#include "pq/views/mos_wheel/mos_wheel.h"
#include "pq/views/prefs/audio_prefs.h"
#include "shell_widgets.h"

namespace pq::views::shell {

using namespace pq::ui;

namespace {

constexpr Ticks kSixteenth = kTicksPerWhole / 16;
constexpr double kMinTempo = 20.0, kMaxTempo = 999.0;  // Live's tempo range
constexpr double kMaxLoopSixteenths = 16.0 * 4.0 * 4096.0;
constexpr int32_t kDenominators[] = {1, 2, 4, 8, 16};

int denominatorIndex(int32_t d) noexcept {
  for (int i = 0; i < 5; ++i)
    if (kDenominators[i] == d) return i;
  return 2;
}

// Splits "a.b.c" (spaces ignored) into up to three integers; false on anything else.
bool splitDotted(std::string_view s, int64_t out[3], int& count) {
  count = 0;
  std::string clean;
  for (char c : s)
    if (c != ' ') clean += c;
  std::string_view v = clean;
  while (!v.empty()) {
    if (count == 3) return false;
    const size_t dot = v.find('.');
    const std::string_view part = v.substr(0, dot);
    int64_t n = 0;
    const auto r = std::from_chars(part.data(), part.data() + part.size(), n);
    if (part.empty() || r.ec != std::errc{} || r.ptr != part.data() + part.size()) return false;
    out[count++] = n;
    if (dot == std::string_view::npos) break;
    v.remove_prefix(dot + 1);
    if (v.empty()) return false;
  }
  return count > 0;
}

}  // namespace

// --- formatting -----------------------------------------------------------------------------------------

std::string formatPosition(const TimeSigMap& sigs, Ticks t) {
  const RulerPosition p = rulerPosition(sigs, t);
  char buf[48];
  std::snprintf(buf, sizeof buf, "%lld. %d. %d", static_cast<long long>(p.bar), p.beat, p.sixteenth);
  return buf;
}

std::string formatDuration(const TimeSigMap& sigs, Ticks at, Ticks length) {
  const TimeSignature sig = sigs.signatureAt(at);
  const Ticks bar = ticksPerBar(sig), beat = ticksPerBeat(sig);
  const Ticks l = std::max<Ticks>(0, length);
  char buf[48];
  std::snprintf(buf, sizeof buf, "%lld. %lld. %lld", static_cast<long long>(l / bar), static_cast<long long>((l % bar) / beat),
                static_cast<long long>((l % beat) / kSixteenth));
  return buf;
}

std::optional<Ticks> parsePosition(const TimeSigMap& sigs, std::string_view text) {
  int64_t v[3] = {1, 1, 1};
  int n = 0;
  if (!splitDotted(text, v, n)) return std::nullopt;
  if (v[0] < 1 || (n > 1 && v[1] < 1) || (n > 2 && v[2] < 1)) return std::nullopt;
  const int64_t beat = n > 1 ? v[1] : 1, six = n > 2 ? v[2] : 1;
  return sigs.barBeatToTicks({v[0] - 1, beat - 1, (six - 1) * kSixteenth});
}

std::optional<Ticks> parseDuration(const TimeSigMap& sigs, Ticks at, std::string_view text) {
  int64_t v[3] = {0, 0, 0};
  int n = 0;
  if (!splitDotted(text, v, n)) return std::nullopt;
  for (int i = 0; i < n; ++i)
    if (v[i] < 0) return std::nullopt;
  const TimeSignature sig = sigs.signatureAt(at);
  return v[0] * ticksPerBar(sig) + (n > 1 ? v[1] : 0) * ticksPerBeat(sig) + (n > 2 ? v[2] : 0) * kSixteenth;
}

// --- TransportButton ------------------------------------------------------------------------------------

TransportButton::TransportButton(std::string name, Icon icon) : Control(std::move(name)), icon_(icon) {
  setFocusable(false);
  setCursor(ui::Cursor::Pointer);
}

void TransportButton::setOn(bool on) {
  if (on == on_) return;
  on_ = on;
  markDirty();
}

bool TransportButton::onPointer(const PointerEvent& e) {
  if (e.button == PointerButton::Right && onContext) {  // T6.6
    if (e.type == PointerType::Down) onContext();
    return e.type == PointerType::Down || e.type == PointerType::Up;
  }
  if (e.button != PointerButton::Left) return false;
  if (e.type == PointerType::Down) {
    setPressed(true);
    if (onPress) onPress();
    return true;
  }
  if (e.type == PointerType::Up) {
    setPressed(false);
    return true;
  }
  return false;
}

void TransportButton::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const VisualState v = visualState();
  const IRect r = rect();
  Rgba onCol = th->accent.activator;
  if (icon_ == Icon::Record) onCol = th->accent.arm;
  if (icon_ == Icon::Automation) onCol = th->accent.automationMode;  // AR.1: Live lights it red (BR22.B: a theme may not)
  // On the window-coloured control bar the switches are panel-coloured (Live's transport; Q107.1 option B).
  Rgba fill = v.disabled ? th->surface.panel : on_ ? onCol : th->surface.panel;
  if (!v.disabled) {
    if (v.pressed) fill = on_ ? paint::pressOf(fill) : th->control.fill;
    else if (v.hover) fill = on_ ? paint::hoverOf(fill) : th->surface.raised;
  }
  paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), fill, th->control.border);
  Rgba ink = v.disabled ? th->text.disabled : on_ ? th->text.onAccent : th->text.primary;
  if (icon_ == Icon::Record && !on_ && !v.disabled) ink = th->accent.arm;
  const float cx = static_cast<float>(r.x) + static_cast<float>(r.w) * 0.5f;
  const float cy = static_cast<float>(r.y) + static_cast<float>(r.h) * 0.5f;
  const float s = std::floor(std::min(static_cast<float>(r.w), static_cast<float>(r.h)) * 0.5f);  // icon box, device px
  switch (icon_) {
    case Icon::Play: {
      const float h = s * 0.5f, w = s * 0.86f;
      ctx.dl.addTriangleFilled({cx - w * 0.42f, cy - h}, {cx + w * 0.58f, cy}, {cx - w * 0.42f, cy + h}, ink);
      break;
    }
    case Icon::Stop: {
      const float h = std::round(s * 0.42f);
      ctx.dl.addRectFilled({std::round(cx - h), std::round(cy - h), std::round(cx - h) + 2 * h, std::round(cy - h) + 2 * h}, ink);
      break;
    }
    case Icon::Record: ctx.dl.addCircleFilled({cx, cy}, s * 0.45f, ink); break;
    case Icon::Capture: {
      // M6 review L22: "get back what was just played": an arrow turning back (an open arc over the top, its head at
      // the left pointing down) over three note bars stepping up. Unlike Loop's closed ring, it reads as a return.
      constexpr float kPi = 3.14159265f;
      const float rad = std::round(s * 0.6f), t = std::max(1.0f, ctx.scale.exact(1.25f));
      const float ay = std::round(cy - s * 0.15f), ax = cx + s * 0.1f;
      ctx.dl.addArcStroke({ax, ay}, rad, -kPi, -0.1f * kPi, ink, t);
      const float hx = ax - rad, hs = std::max(3.0f, std::round(s * 0.35f));
      ctx.dl.addTriangleFilled({hx - hs, ay - 0.5f}, {hx + hs, ay - 0.5f}, {hx, ay + hs}, ink);
      const float nw = std::max(3.0f, std::round(s * 0.4f)), nh = std::max(2.0f, std::round(s * 0.25f));
      const float x0 = std::round(hx + hs * 0.5f + 1.0f), base = std::round(cy + s * 0.75f);
      const float rise = std::max(2.0f, std::round(s * 0.25f));
      for (int k = 0; k < 3; ++k) {
        const float x = x0 + static_cast<float>(k) * (nw + 1.0f), y = base - nh - static_cast<float>(k) * rise;
        ctx.dl.addRectFilled({x, y, x + nw, y + nh}, ink);
      }
      break;
    }
    case Icon::Loop: {
      // A loop arrow: an open ring with an arrowhead, like Live's loop switch.
      const float rad = s * 0.42f, t = std::max(1.0f, ctx.scale.exact(1.5f));
      constexpr float kPi = 3.14159265f;
      const float a0 = -0.35f * kPi, a1 = 1.45f * kPi;
      ctx.dl.addArcStroke({cx, cy}, rad, a0, a1, ink, t);
      const float ex = cx + rad * std::cos(a0), ey = cy + rad * std::sin(a0);
      const float hs = std::max(2.5f, s * 0.22f);
      ctx.dl.addTriangleFilled({ex - hs, ey - hs * 0.9f}, {ex + hs * 0.9f, ey + hs * 0.25f}, {ex - hs * 0.6f, ey + hs}, ink);
      break;
    }
    case Icon::Metronome: {  // T6.6: a metronome's body (a trapezoid) with its pendulum leaning right
      const float h = s * 0.5f, top = s * 0.12f, base = s * 0.4f;
      const Vec2 body[4] = {{cx - top, cy - h}, {cx + top, cy - h}, {cx + base, cy + h}, {cx - base, cy + h}};
      ctx.dl.addConvexPolyFilled(body, ink);
      const float t = std::max(1.0f, ctx.scale.exact(1.25f));
      const Vec2 p0{cx, cy + h * 0.55f}, p1{cx + s * 0.38f, cy - h * 0.95f};
      const float dx = p1.x - p0.x, dy = p1.y - p0.y, len = std::sqrt(dx * dx + dy * dy);
      const float nx = -dy / len * t * 0.5f, ny = dx / len * t * 0.5f;
      const Vec2 rod[4] = {{p0.x + nx, p0.y + ny}, {p1.x + nx, p1.y + ny}, {p1.x - nx, p1.y - ny}, {p0.x - nx, p0.y - ny}};
      ctx.dl.addConvexPolyFilled(rod, fill);  // cut into the body in the button's colour
      break;
    }
    case Icon::Keyboard: {  // KB.1: a piano octave seen from above: four white keys, two black ones between them
      const float t = std::max(1.0f, std::round(ctx.scale.exact(1.0f)));
      const float w = std::round(s * 0.8f), h = std::round(s * 0.55f);
      const float x0 = std::round(cx - w), y0 = std::round(cy - h), x1 = x0 + 2 * w, y1 = y0 + 2 * h;
      ctx.dl.addRectStroke({x0, y0, x1, y1}, ink, t);
      const float kw = (x1 - x0) / 4.0f;
      for (int k = 1; k < 4; ++k) ctx.dl.addVLine(std::round(x0 + kw * static_cast<float>(k)), y0, y1, ink, t);
      const float bw = std::max(2.0f, std::round(kw * 0.6f)), bh = std::round((y1 - y0) * 0.58f);
      for (int k = 1; k < 3; ++k) {
        const float bx = std::round(x0 + kw * static_cast<float>(k) - bw * 0.5f);
        ctx.dl.addRectFilled({bx, y0, bx + bw, y0 + bh}, ink);
      }
      break;
    }
    case Icon::Automation: {  // AR.1: an envelope — a line through three breakpoints (rising, then falling)
      const float t = std::max(1.0f, ctx.scale.exact(1.25f));
      const Vec2 p[4] = {{cx - s * 0.75f, cy + s * 0.4f}, {cx - s * 0.2f, cy - s * 0.4f}, {cx + s * 0.25f, cy + s * 0.1f},
                         {cx + s * 0.75f, cy - s * 0.3f}};
      for (int k = 0; k < 3; ++k) {  // each segment a thin quad (as the metronome's rod)
        const float dx = p[k + 1].x - p[k].x, dy = p[k + 1].y - p[k].y, len = std::sqrt(dx * dx + dy * dy);
        const float nx = -dy / len * t * 0.5f, ny = dx / len * t * 0.5f;
        const Vec2 q[4] = {{p[k].x + nx, p[k].y + ny}, {p[k + 1].x + nx, p[k + 1].y + ny},
                           {p[k + 1].x - nx, p[k + 1].y - ny}, {p[k].x - nx, p[k].y - ny}};
        ctx.dl.addConvexPolyFilled(q, ink);
      }
      const float d = std::max(1.5f, std::round(s * 0.16f));
      for (int k = 1; k < 3; ++k) ctx.dl.addCircleFilled(p[k], d, ink);
      break;
    }
    case Icon::Lock: {
      // LK.1b / BR17.E: a padlock — a body and its shackle over it. Closed (on): both legs in the body. Open (off): the
      // shackle lifted straight up, its right leg still in the body, the left one ending short above it. Both states
      // stay inside the icon box (the arch's top at most 0.9 s above the centre; nothing moves sideways).
      constexpr float kPi = 3.14159265f;
      const float t = std::max(1.0f, std::round(ctx.scale.exact(1.25f)));
      const float bw = std::round(s * 0.62f), bh = std::round(s * 0.75f);
      const float bx0 = std::round(cx - bw), by0 = std::round(cy);
      ctx.dl.addRectFilled({bx0, by0, bx0 + 2.0f * bw, by0 + bh}, ink);
      const float sr = std::round(bw * 0.6f), leg = std::round(s * 0.25f);
      const float lift = on_ ? 0.0f : std::round(s * 0.25f);
      const float ax = bx0 + bw, ay = by0 - leg - lift;
      ctx.dl.addArcStroke({ax, ay}, sr, -kPi, 0.0f, ink, t);
      ctx.dl.addVLine(ax + sr, ay, by0, ink, t);                       // the right leg: always into the body
      ctx.dl.addVLine(ax - sr, ay, on_ ? by0 : ay + leg * 0.5f, ink, t);  // the left leg: in (closed), or short (open)
      break;
    }
    case Icon::Menu: {  // T6.6: a small down arrow
      const float a = std::max(2.0f, std::floor(static_cast<float>(r.h) * 0.17f));  // the button is narrow: by its height
      ctx.dl.addTriangleFilled({cx - a, cy - a * 0.5f}, {cx + a, cy - a * 0.5f}, {cx, cy + a * 0.6f}, ink);
      break;
    }
  }
}

// --- PositionDisplay ------------------------------------------------------------------------------------

PositionDisplay::PositionDisplay(std::string name) : Control(std::move(name)) {}

void PositionDisplay::setText(std::string text) {
  if (text == text_) return;
  text_ = std::move(text);
  markDirty();
}

void PositionDisplay::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const IRect r = rect();
  paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), th->surface.panel, th->field.border);
  if (const ThemeFonts* f = ctx.res.uiFonts)
    paint::text(ctx, f->numeric, r, text_, th->text.primary, TextAlign::Center, ctx.scale.px(4), ctx.scale.px(4));
}

// --- CpuMeter -------------------------------------------------------------------------------------------

CpuMeter::CpuMeter(ViewContext& ctx) : Control("cpu"), ctx_(ctx) {
  setFocusable(false);
  if (AudioPrefsPort* port = ctx_.audioPrefs()) underruns_ = port->diskUnderruns();
}

void CpuMeter::poll() {
  AudioPrefsPort* port = ctx_.audioPrefs();
  std::string t = "CPU \xE2\x80\x93";
  bool disk = false;
  if (port) {
    const CpuLoad load = port->cpuLoad(cursor_);
    processLoad_ = load.process;
    if (load.engine >= 0.0) {
      // PX.1: an engine that idles or plays a light project uses well under 1 % of the buffer; a whole number read
      // "CPU 0 %" there, which looked like a meter that does not measure. Two decimals (user 2026-12-07), no space
      // before the sign ("CPU 0.42%").
      const double e = std::min(load.engine, 999.0);
      char buf[32];
      std::snprintf(buf, sizeof buf, "CPU %.2f%%", e);
      t = buf;
    }
    const uint64_t u = port->diskUnderruns();  // T5.4: the disk indicator
    const double now = static_cast<double>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                               std::chrono::steady_clock::now().time_since_epoch()).count()) * 1e-3;
    if (u > underruns_) diskUntil_ = now + 2.0;
    underruns_ = u;
    if (now < diskUntil_) {
      t = "DISK";
      disk = true;
    }
  }
  if (t != text_ || disk != disk_) {
    text_ = std::move(t);
    disk_ = disk;
    markDirty();
  }
}

ui::InfoText CpuMeter::info() const {  // T6.6: the PDC total, read when hovered
  const double ms = ctx_.transport().outputLatencyMs();
  char buf[160];
  infoBody_ = "How much of each audio buffer's time the audio engine spends computing it (100 % is the limit: past it the "
              "audio drops out). It updates twice a second while the engine runs (playback, or notes played while "
              "stopped) and holds its last reading while the engine sleeps. It reads DISK for two seconds when the "
              "disk could not deliver a streamed sample in time (that part played silence).";
  if (processLoad_ >= 0.0) {  // PX.1: Task Manager's figure, for comparison
    std::snprintf(buf, sizeof buf, " The whole app (interface, audio, plugins) used %.1f %% of all CPU cores' time at "
                  "that reading.", processLoad_);
    infoBody_ += buf;
  }
  if (AudioPrefsPort* port = ctx_.audioPrefs(); port != nullptr)  // AF.3
    if (const double live = port->liveLoad(); live >= 0.0) {
      std::snprintf(buf, sizeof buf, " With every track playing live it would read about %.0f%%: heavy tracks you left alone play "
                    "a recording.", live);
      infoBody_ += buf;
    }
  std::snprintf(buf, sizeof buf, " Plugin delay compensation: the output is %.1f ms behind the transport.", ms);
  infoBody_ += buf;
  // M6 review H2: a Complex clip that found every stretcher busy plays as Tones until one frees (the pool is sized from
  // the project's Complex clips, so this is rare): say so instead of failing silently.
  if (AudioPrefsPort* port = ctx_.audioPrefs(); port != nullptr) {
    if (const uint64_t f = port->stretchFallbacks(); f > 0) {
      std::snprintf(buf, sizeof buf, " Complex warping: %llu clip start%s found no free stretcher and played as Tones until one freed.",
                    static_cast<unsigned long long>(f), f == 1 ? "" : "s");
      infoBody_ += buf;
    }
  }
  return {"CPU Load Meter", infoBody_};
}

bool CpuMeter::active() const {
  if (ctx_.transport().playhead().playing) return true;
  AudioPrefsPort* port = ctx_.audioPrefs();
  return port != nullptr && port->engineAwake();
}

void CpuMeter::activityChanged() {
  const bool on = active();
  if (on && timer_ == 0) {
    poll();
    timer_ = requestTimer(0.5);
  } else if (!on && timer_ != 0) {
    cancelTimer(timer_);
    timer_ = 0;
    poll();  // the last reading
  } else if (!on && text_ == "CPU \xE2\x80\x93") {
    poll();  // PX.1: the first reading (the port was just attached): idle shows the engine's idle load, not a dash
  }
}

void CpuMeter::onTimer(uint32_t id) {
  if (id != timer_) return;
  timer_ = 0;
  poll();
  if (active()) timer_ = requestTimer(0.5);  // else that was the last reading
}

void CpuMeter::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const IRect r = rect();
  paint::box(ctx.dl, r, ctx.scale.exact(th->radius.control), th->surface.panel, th->field.border);
  if (const ThemeFonts* f = ctx.res.uiFonts)
    paint::text(ctx, f->numeric, r, text_, disk_ ? th->accent.arm : th->text.primary, TextAlign::Center,
                ctx.scale.px(4), ctx.scale.px(4));
}

// --- ControlBar -----------------------------------------------------------------------------------------

namespace {

Widget& gap(Widget& row, float w) {
  auto& g = row.add<Widget>();
  g.setWidth(Length::fixed(w));
  g.setHittable(false);
  return g;
}

Widget& spring(Widget& row) {
  auto& g = row.add<Widget>();
  g.setWidth(Length::flex(1));
  g.setHittable(false);
  return g;
}

template <class W>
W& sized(W& w, float width, float height = 20) {
  w.setSize(Length::fixed(width), Length::fixed(height));
  return w;
}

}  // namespace

template <class MakeCommand>
void ControlBar::bindGesture(ValueControl& c, const char* label, MakeCommand make) {
  c.onGestureBegin = [this, label] { (void)ctx_.store().beginGesture(label); };
  c.onChange = [this, make](double v) {
    if (Status s = ctx_.store().dispatch(make(v)); !s) ctx_.setStatus(s.error().message);
  };
  c.onGestureEnd = [this] {
    if (ctx_.store().inGesture()) (void)ctx_.store().commitGesture();
    refreshDocument();  // a value the document refused (clamped) snaps back
  };
  c.onGestureCancel = [this] {  // Esc / window focus lost: nothing recorded
    if (ctx_.store().inGesture()) (void)ctx_.store().cancelGesture();
    refreshDocument();
  };
}

ControlBar::ControlBar(ViewContext& ctx) : Widget("control-bar"), ctx_(ctx) {
  setLayout(LayoutKind::Custom);  // (a row: arrange)
  setHeight(Length::fixed(32));
  setPadding({8, 6, 8, 6});
  setGap(4);
  setAlign(Align::Start, Align::Center);

  // Tempo and time signature (left, as in Live).
  ValueSpec tempo;
  tempo.min = kMinTempo;
  tempo.max = kMaxTempo;
  tempo.def = 120.0;
  tempo.step = 0.01;
  tempo.decimals = 2;
  tempo.dragPixels = kMaxTempo - kMinTempo;  // 1 BPM per logical px, Shift: 0.1
  tempo.keyStep = 1.0;
  tempo_ = &sized(add<DragBox>("tempo", tempo), 58);
  tempo_->setStyle(DragBox::Style::OnWindow);
  tempo_->setDoubleClickTypes(true);
  tempo_->setInfo("Song Tempo", "The tempo of the song in beats per minute. Drag up or down to change it (Shift: fine), "
                                "double-click or Ctrl+click to type a value, Delete returns it to 120.");
  bindGesture(*tempo_, "Change Tempo", [this](double v) -> doc::Command {
    std::vector<TempoPoint> pts = ctx_.doc()->timeline->tempo;
    pts.front().bpm = v;
    return doc::SetTempoMap{std::move(pts)};
  });
  gap(*this, 4);

  ValueSpec num;
  num.min = 1;
  num.max = 99;
  num.def = 4;
  num.step = 1;
  num.decimals = 0;
  num.dragPixels = 98 * 6;
  sigNum_ = &sized(add<DragBox>("sig-numerator", num), 24);
  sigNum_->setStyle(DragBox::Style::OnWindow);
  sigNum_->setInfo("Time Signature Numerator", "Beats per bar of the song's time signature (its first signature).");
  auto& slash = sized(add<Label>("sig-slash", "/", FontRoleId::Small, TextTone::Secondary, TextAlign::Center), 8);
  slash.setHittable(false);
  ValueSpec den;
  den.min = 0;
  den.max = 4;
  den.def = 2;
  den.step = 1;
  den.decimals = 0;
  den.dragPixels = 4 * 16;
  sigDen_ = &sized(add<DragBox>("sig-denominator", den), 24);
  sigDen_->setStyle(DragBox::Style::OnWindow);
  sigDen_->formatter = [](double v) { return std::to_string(kDenominators[std::clamp(static_cast<int>(v), 0, 4)]); };
  sigDen_->parser = [](std::string_view t) -> std::optional<double> {
    int d = 0;
    const auto r = std::from_chars(t.data(), t.data() + t.size(), d);
    if (r.ec != std::errc{} || r.ptr != t.data() + t.size()) return std::nullopt;
    for (int i = 0; i < 5; ++i)
      if (kDenominators[i] == d) return static_cast<double>(i);
    return std::nullopt;
  };
  sigDen_->setSpec(sigDen_->spec());  // format with the formatter
  sigDen_->setInfo("Time Signature Denominator", "The note value of one beat: 1, 2, 4, 8 or 16.");
  auto setSig = [this](int32_t numerator, int32_t denominator) -> doc::Command {
    std::vector<TimeSigChange> ch = ctx_.doc()->timeline->signatures;
    ch.front().sig = {numerator, denominator};
    return doc::SetTimeSignatures{std::move(ch)};
  };
  bindGesture(*sigNum_, "Change Time Signature", [this, setSig](double v) {
    return setSig(static_cast<int32_t>(v), ctx_.doc()->timeline->signatures.front().sig.denominator);
  });
  bindGesture(*sigDen_, "Change Time Signature", [this, setSig](double v) {
    return setSig(ctx_.doc()->timeline->signatures.front().sig.numerator, kDenominators[std::clamp(static_cast<int>(v), 0, 4)]);
  });

  gap(*this, 8);
  // T6.6: the metronome (Live keeps it beside the signature): a click toggles it; the arrow or a right click opens its
  // menu (count-in, level, cue output).
  metronome_ = &sized(add<TransportButton>("metronome", TransportButton::Icon::Metronome), 24);
  metronome_->setInfo("Metronome", "Turns the click on or off: it plays on every beat while the transport runs, accented "
                                   "on the first beat of each bar, in time with what you hear. Right-click or use the "
                                   "arrow beside it for the count-in, its level and the output it plays on. Exports "
                                   "never contain it.");
  metronome_->onPress = [this] {
    doc::RecordSettings r = ctx_.doc()->record;
    r.metronome = !r.metronome;
    if (Status s = ctx_.store().dispatch(doc::SetRecordSettings{r}); !s) ctx_.setStatus(s.error().message);
  };
  metronome_->onContext = [this] { openMetronomeMenu(); };
  metronomeMenu_ = &sized(add<TransportButton>("metronome-menu", TransportButton::Icon::Menu), 12);
  metronomeMenu_->setInfo("Metronome Options", "Count-in before recording (none, 1, 2 or 4 bars), the click's level and "
                                               "whether it plays on the cue output.");
  metronomeMenu_->onPress = [this] { openMetronomeMenu(); };

  spring(*this);

  // Position and transport (centre).
  position_ = &sized(add<PositionDisplay>("position"), 74);
  position_->setInfo("Arrangement Position", "The playback position in bars, beats and sixteenths. While stopped it "
                                             "shows the start marker, where Space starts playback.");
  play_ = &sized(add<TransportButton>("play", TransportButton::Icon::Play), 28);
  play_->setInfo("Play", "Starts playback from the start marker (Space); while playing, starts again from it. Shift+Space "
                        "continues from where playback stopped.");
  play_->onPress = [this] { ctx_.play(); };
  stop_ = &sized(add<TransportButton>("stop", TransportButton::Icon::Stop), 28);
  stop_->setInfo("Stop", "Stops playback (Space). Press again while stopped to return the start marker to the beginning.");
  stop_->onPress = [this] { ctx_.stopButton(); };
  record_ = &sized(add<TransportButton>("record", TransportButton::Icon::Record), 28);
  record_->setInfo("Arrangement Record (F9)", "Records the armed tracks: audio inputs to WAV, notes from MIDI and the "
                                             "computer keyboard. Stopped: counts in (the metronome menu's Count-In) and "
                                             "records from the start marker; playing: records from the playhead; "
                                             "recording: stops recording (playback goes on). Lit while counting in "
                                             "(a press then cancels) and while recording.");
  record_->onPress = [this] { ctx_.record(); };
  // AR.1: Automation Arm (Live keeps it beside Arrangement Record): on, moving a parameter while recording records it.
  automationArm_ = &sized(add<TransportButton>("automation-arm", TransportButton::Icon::Automation), 28);
  automationArm_->setInfo("Automation Arm", "While on (lit), moving any automatable control while Arrangement Record runs "
                                            "records it into that parameter's automation lane at the playhead: a knob, "
                                            "fader, macro, cable amount or tuning value is written for as long as you "
                                            "hold it, and on release the lane's automation plays again. The lane is made "
                                            "when there is none. Recording plus its automation is one undo step. Off: "
                                            "recording leaves automation alone.");
  automationArm_->onPress = [this] {
    doc::RecordSettings r = ctx_.doc()->record;
    r.automationArm = !r.automationArm;
    if (Status s = ctx_.store().dispatch(doc::SetRecordSettings{r}); !s) ctx_.setStatus(s.error().message);
  };
  // T6.9: Capture MIDI (Live keeps it beside Arrangement Record).
  capture_ = &sized(add<TransportButton>("capture-midi", TransportButton::Icon::Capture), 28);
  capture_->setInfo("Capture MIDI (Ctrl+Shift+C)", "Turns what you just played on the armed or monitored MIDI tracks into a "
                                                 "clip, without having recorded it. Playing: the notes since the last "
                                                 "capture (or the last phrase) where you played them. Stopped: a looped "
                                                 "clip at the insert marker's bar, the tempo taken from your playing (it "
                                                 "becomes the song tempo while the project has no clips).");
  capture_->onPress = [this] { ctx_.captureMidi(); };
  gap(*this, 10);

  // Loop switch, loop start and length.
  loop_ = &sized(add<TransportButton>("loop", TransportButton::Icon::Loop), 28);
  loop_->setInfo("Loop Switch", "Turns the arrangement loop on or off. While it is on, playback repeats the loop brace.");
  loop_->onPress = [this] {
    doc::LoopRegion l = ctx_.doc()->loop;
    l.enabled = !l.enabled;
    if (Status s = ctx_.store().dispatch(doc::SetLoop{l}); !s) ctx_.setStatus(s.error().message);
  };
  ValueSpec ls;
  ls.min = 0;
  ls.max = kMaxLoopSixteenths;
  ls.step = 1;
  ls.decimals = 0;
  ls.dragPixels = kMaxLoopSixteenths;  // one sixteenth per logical px
  ls.keyStep = 4;
  loopStart_ = &sized(add<DragBox>("loop-start", ls), 66);
  loopStart_->setStyle(DragBox::Style::OnWindow);
  loopStart_->setInfo("Loop Start", "Where the arrangement loop begins (bar. beat. sixteenth). Drag or type to move the "
                                    "loop; its length stays.");
  loopStart_->formatter = [this](double v) {
    return formatPosition(ctx_.doc()->timeline->sigMap, static_cast<Ticks>(std::llround(v)) * kSixteenth);
  };
  loopStart_->parser = [this](std::string_view t) -> std::optional<double> {
    const auto ticks = parsePosition(ctx_.doc()->timeline->sigMap, t);
    if (!ticks) return std::nullopt;
    return static_cast<double>(*ticks / kSixteenth);
  };
  bindGesture(*loopStart_, "Move Loop", [this](double v) -> doc::Command {
    doc::LoopRegion l = ctx_.doc()->loop;
    const Ticks len = l.end - l.start;
    l.start = static_cast<Ticks>(std::llround(v)) * kSixteenth;
    l.end = l.start + len;
    return doc::SetLoop{l};
  });
  ValueSpec ll = ls;
  ll.min = 1;
  loopLength_ = &sized(add<DragBox>("loop-length", ll), 66);
  loopLength_->setStyle(DragBox::Style::OnWindow);
  loopLength_->setInfo("Loop Length", "The length of the arrangement loop (bars. beats. sixteenths).");
  loopLength_->formatter = [this](double v) {
    const doc::Project& p = *ctx_.doc();
    return formatDuration(p.timeline->sigMap, p.loop.start, static_cast<Ticks>(std::llround(v)) * kSixteenth);
  };
  loopLength_->parser = [this](std::string_view t) -> std::optional<double> {
    const doc::Project& p = *ctx_.doc();
    const auto ticks = parseDuration(p.timeline->sigMap, p.loop.start, t);
    if (!ticks || *ticks < kSixteenth) return std::nullopt;
    return static_cast<double>(*ticks / kSixteenth);
  };
  bindGesture(*loopLength_, "Change Loop Length", [this](double v) -> doc::Command {
    doc::LoopRegion l = ctx_.doc()->loop;
    l.end = l.start + static_cast<Ticks>(std::llround(v)) * kSixteenth;
    return doc::SetLoop{l};
  });

  // T8.1: macro mode's lamp (click = action macro.toggle, Ctrl+CapsLock; lit with the layer while on) sits at the right
  // end of the spring between the transport and the right-hand group, so nothing else moves (the spring keeps room for it).
  {
    auto& sp = add<Widget>();  // unnamed: transparent in widget paths
    sp.setLayout(LayoutKind::Row);
    sp.setAlign(Align::End, Align::Center);
    sp.setWidth(Length::flex(1, 136));  // MACRO + MIDI (MM.2: the chip, CPU, grid and readout gave up 36 px for it at 1280)
    sp.setHeight(Length::fixed(20));
    sp.setHittable(false);
    lamps_ = &sp;
    macroLamp_ = &sized(sp.add<MacroLamp>(ctx_), 96, 17);
    macroLamp_->setWidth(Length::flex(1, 0, 96));  // BR22.L: narrower in a narrow bar
    gap(sp, 4);
    // MM.2: MIDI Map mode's switch beside it (Live's "MIDI"; action mapping.toggleMidiMap, Ctrl+M), lit while on.
    midiMap_ = &sized(sp.add<Toggle>("midi-map", "MIDI", ToggleStyle::Accent, ctx_.midiMapMode()), 32, 17);
    midiMap_->setFocusable(false);
    midiMap_->setInfo("MIDI Map Mode", "Switches MIDI Map mode on or off (Ctrl+M). While on, every control a MIDI controller "
                                       "can move is tinted: click one, then move a knob, fader or key of the controller. The "
                                       "mapping list shows every mapping (range, takeover, removal). Esc ends it.");
    midiMap_->onToggle = [this](bool on) { ctx_.setMidiMapMode(on); };
    gap(sp, 4);
  }
  // GU2.1: the groove window on the arrangement's selection.
  auto& grooveButton = sized(add<Button>("groove", "Groove"), 52, 17);
  grooveButton.setFocusable(false);
  grooveButton.setInfo("Groove", "Shapes when the selection plays (swing, uneven patterns): highlight bars on one or more tracks, "
                                 "or a clip, then press this or G. It affects only those tracks and bars.");
  grooveButton.onClick = [this] {
    if (const ActionIndex a = ctx_.actions().find("arrangement.openGroove"); a != kNoAction) (void)ctx_.actions().invoke(a);
  };
  gap(*this, 4);
  // Right: the selected track's tuning (tunings are first-class: a chip like the header's), the CPU meter and the grid.
  auto& chip = sized(add<TuningChip>("tuning", ctx_), 120, 17);
  chip.setInfo("Tuning of the Selected Track", "The named tuning the selected track plays in (with no track selected: the "
                                               "project's default tuning). Click: the MOS wheel edits it. Right-click: "
                                               "choose the track's tuning, or the project's default (Project Default).");
  chip.setOffersProjectDefault(true);  // TU.3
  tuningChip_ = &chip;
  gap(*this, 4);
  cpu_ = &sized(add<CpuMeter>(ctx_), 76, 17);
  gap(*this, 4);  // (LK.1b: the right group's gaps 6 → 4 make room for the padlock)
  grid_ = &sized(add<GridReadout>(ctx_), 84);
  grid_->setInfo("Grid", "The editing grid of the arrangement and the clip view. With a density beside it (1/16 Narrow) it "
                         "is adaptive: its step follows the zoom; alone (1/16) it is fixed. Click for the grid menu. "
                         "Ctrl+1 / Ctrl+2 make it narrower / wider, Ctrl+3 triplet, Ctrl+4 snap, Ctrl+5 fixed or adaptive.");
  // KB.1: the computer MIDI keyboard (Live keeps its switch at the top right): a click toggles it (action keyboard.toggleComputerMidi; no default key since KB.help);
  // the arrow or a right click opens its menu; while on, the readout beside it shows the equave offset and velocity.
  gap(*this, 4);
  keyboardReadout_ = &sized(add<Label>("keyboard-readout", "", FontRoleId::Small, TextTone::Secondary, TextAlign::Right), 48);
  keyboardReadout_->setHittable(false);
  gap(*this, 4);
  // LK.1 (Live's Lock Envelopes): off (the default), automation follows the clips it lies under.
  // LK.1b: a padlock (closed and lit while locked), as compact as the keyboard's switch. BR17.E: left of that switch.
  lockEnvelopes_ = &sized(add<TransportButton>("lock-envelopes", TransportButton::Icon::Lock), 18);
  lockEnvelopes_->setTooltip("Lock envelopes: automation stays put when clips move");
  lockEnvelopes_->setInfo("Lock Envelopes", "Off (the default): moving, nudging, copying, duplicating (Ctrl+D) or pasting a "
                                            "clip takes the automation of its time range on its track along with it. On: "
                                            "the automation stays where it is in time while clips move. Saved with the "
                                            "project; one undo step.");
  lockEnvelopes_->onPress = [this] {
    (void)ctx_.store().dispatch(doc::SetLockEnvelopes{!ctx_.doc()->lockEnvelopes});
    refreshDocument();
  };
  gap(*this, 2);
  keyboard_ = &sized(add<TransportButton>("computer-keyboard", TransportButton::Icon::Keyboard), 24);
  keyboard_->onPress = [this] {
    ComputerKeyboard& k = ctx_.computerKeyboard();
    k.setActive(!k.active());
  };
  keyboard_->onContext = [this] { openKeyboardMenu(); };
  keyboardMenu_ = &sized(add<TransportButton>("computer-keyboard-menu", TransportButton::Icon::Menu), 12);
  keyboardMenu_->setInfo("Computer MIDI Keyboard Options", "The layout for tunings that are not 12 degrees per equave "
                                                           "(1Row or Continuous), the equave offset and the velocity.");
  keyboardMenu_->onPress = [this] { openKeyboardMenu(); };
  minWidths_ = {{tempo_, 48.0f},     {position_, 62.0f},      {play_, 24.0f},  {stop_, 24.0f}, {record_, 24.0f},
                {automationArm_, 24.0f}, {capture_, 24.0f},   {loop_, 24.0f},  {loopStart_, 52.0f}, {loopLength_, 52.0f},
                {lamps_, 96.0f},     {&grooveButton, 46.0f},  {&chip, 60.0f},  {cpu_, 70.0f},  {grid_, 44.0f}};
  docSub_ = ctx_.subscribe([this](const doc::StoreEvent&) {
    refreshDocument();
    refreshKeyboard();  // KB.1: the keyboard track's tuning may have changed size
    macroLamp_->refresh();  // T8.1: the open clip's tuning names the tempered layer
  });
  viewSub_ = ctx_.observe([this](uint32_t what) {
    if (what & view_change::kTransport) {
      refreshTransport();
      cpu_->activityChanged();
    }
    if (what & view_change::kSignal) cpu_->activityChanged();  // PX.1: the engine woke (a note while stopped)
    if (what & view_change::kGrid) grid_->setText(ctx_.gridLabel());
    if (what & (view_change::kSelection | view_change::kProject)) refreshTuningChip();
    if (what & (view_change::kMacro | view_change::kDetailClip | view_change::kLayout)) macroLamp_->refresh();  // T8.1
    if (what & view_change::kMidiMap) midiMap_->setOn(ctx_.midiMapMode());  // MM.2
    // KB.2: the layout follows the keyboard track's live clip (the clip view's clip, the start marker / playhead).
    if (what & (view_change::kSelection | view_change::kProject | view_change::kKeyboard | view_change::kDetailClip |
                view_change::kLayout | view_change::kTransport))
      refreshKeyboard();
  });
  refreshDocument();
  refreshTransport();
  refreshTuningChip();
  refreshKeyboard();
  grid_->setText(ctx_.gridLabel());
}

// --- the grid (GZ.1) ---

GridReadout::GridReadout(ViewContext& ctx) : Label("grid", "", FontRoleId::Small, TextTone::Secondary, TextAlign::Right), ctx_(ctx) {
  setCursor(Cursor::Pointer);
  setKeepsFocus(true);
}

bool GridReadout::onPointer(const PointerEvent& e) {
  if (e.type != PointerType::Down || (e.button != PointerButton::Left && e.button != PointerButton::Right)) return false;
  (void)openContextMenu(*this, {static_cast<float>(rect().x), static_cast<float>(rect().bottom())}, gridMenuItems(ctx_));
  return true;
}

void ControlBar::refreshTuningChip() {
  auto& chip = static_cast<TuningChip&>(*tuningChip_);
  const doc::Project& p = *ctx_.doc();
  const doc::TrackId t = ctx_.selectedTrack();
  if (t.valid() && doc::findTrackPtr(p, t)) chip.setTarget(TuningTarget::forTrack(t));
  else chip.setTarget(TuningTarget::forProject());  // TU.3: the project's default tuning
}

// KB.1: lit while on; the readout "E+1 V100" while on; the tooltip and info name the layout of the keyboard's track.
void ControlBar::refreshKeyboard() {
  const ComputerKeyboard& k = ctx_.computerKeyboard();
  const ComputerKeyboard::Layout l = ctx_.keyboardLayout();
  const KeyboardShown shown{l, k.scaleMode(), k.active(), k.equave(), k.velocity()};
  if (keyboardShown_ && *keyboardShown_ == shown) return;  // most document edits change none of it
  keyboardShown_ = shown;
  keyboard_->setOn(k.active());
  std::string readout;
  if (k.active())
    readout = "E" + std::string(k.equave() > 0 ? "+" : "") + std::to_string(k.equave()) + " V" + std::to_string(k.velocity());
  if (readout.empty() != keyboardReadout_->text().empty()) invalidateArrange();  // BR22.L: a narrow bar gives it no room while empty
  keyboardReadout_->setText(readout);
  const std::string name = ComputerKeyboard::layoutName(l, k.scaleMode());
  keyboard_->setTooltip("Computer MIDI Keyboard: " + name);
  keyboard_->setInfo("Computer MIDI Keyboard: " + name,
                     "Click to turn it on or off. Plays the armed MIDI tracks (the selected one is armed while no track is armed by hand) from the "
                     "computer keyboard, in the layout of their tuning. " +
                         ComputerKeyboard::layoutKeys(l, k.scaleMode()) +
                         " Right-click or use the arrow beside it for the layout mode, equave and velocity.");
}

void ControlBar::openKeyboardMenu() {  // KB.1
  ComputerKeyboard& k = ctx_.computerKeyboard();
  std::vector<MenuItem> items;
  using Mode = ComputerKeyboard::ScaleMode;
  for (const auto& [label, mode] : {std::pair{"1Row (a row per equave)", Mode::OneRow},
                                    std::pair{"Continuous (consecutive degrees)", Mode::Continuous}}) {
    MenuItem it = MenuItem::item(label, [&k, mode] { k.setScaleMode(mode); });
    it.checked = k.scaleMode() == mode;
    items.push_back(std::move(it));
  }
  items.push_back(MenuItem::sep());
  std::vector<MenuItem> equaves;
  for (int32_t e = ComputerKeyboard::kMaxEquave; e >= ComputerKeyboard::kMinEquave; --e) {
    MenuItem it = MenuItem::item((e > 0 ? "+" : "") + std::to_string(e), [&k, e] { k.setEquave(e); });
    it.checked = k.equave() == e;
    equaves.push_back(std::move(it));
  }
  items.push_back(MenuItem::sub("Equave " + std::string(k.equave() > 0 ? "+" : "") + std::to_string(k.equave()), std::move(equaves)));
  std::vector<MenuItem> velocities;
  for (const int32_t v : {127, 120, 100, 80, 60, 40, 20, 1}) {
    MenuItem it = MenuItem::item(std::to_string(v), [&k, v] { k.setVelocity(v); });
    it.checked = k.velocity() == v;
    velocities.push_back(std::move(it));
  }
  items.push_back(MenuItem::sub("Velocity " + std::to_string(k.velocity()), std::move(velocities)));
  (void)openContextMenu(*keyboardMenu_,
                        {static_cast<float>(keyboard_->rect().x), static_cast<float>(keyboardMenu_->rect().bottom())},
                        std::move(items));
}

ControlBar::~ControlBar() = default;

void ControlBar::arrange(LayoutPass& pass) {
  const IRect r = rect();
  const int32_t left = r.x + pass.px(8), right = r.right() - pass.px(8), top = r.y + pass.px(6), h = r.h - pass.px(6) - pass.px(6);
  const size_t n = childCount();
  // Per child: its width, the narrowest one, whether it is there; the springs (Flex) have their least width.
  struct Cell {
    int32_t w = 0, least = 0;
    bool spring = false, spacer = false, on = true;
  };
  std::array<Cell, 64> cells{};
  assert(n <= cells.size());
  for (size_t i = 0; i < n; ++i) {
    const Widget& c = child(i);
    const Length& l = c.width();
    Cell& k = cells[i];
    k.spring = l.kind == SizeKind::Flex;
    k.w = k.least = pass.px(k.spring ? static_cast<float>(l.min) : l.value);
    k.spacer = !k.spring && c.name().empty();
    for (const auto& [w, least] : minWidths_)
      if (w == &c) k.least = pass.px(least);
  }
  int32_t gap = pass.px(4);
  const auto total = [&](bool least) {
    int32_t sum = 0, shown = 0;
    for (size_t i = 0; i < n; ++i)
      if (cells[i].on) sum += least ? cells[i].least : cells[i].w, ++shown;
    return sum + gap * std::max(shown - 1, 0);
  };
  const auto drop = [&](const Widget* w) {
    for (size_t i = 0; i < n; ++i)
      if (&child(i) == w) cells[i].on = false;
  };
  const int32_t room = right - left;
  const int32_t tight = r.right() - pass.px(2) - left;  // (the padding at the right end gives way first)
  if (total(false) > tight) {
    for (size_t i = 0; i < n; ++i) cells[i].on = !cells[i].spacer;  // the groups' extra spacing
    if (total(false) > tight) gap = pass.px(2);
    if (total(false) > tight && keyboardReadout_->text().empty()) drop(keyboardReadout_);
    if (total(true) > tight) drop(grid_);
    if (total(true) > tight) drop(keyboardReadout_);
    const int32_t wide = total(false), least = total(true);
    if (wide > tight)  // every control the same part of the way to its least width
      for (size_t i = 0; i < n; ++i)
        cells[i].w = cells[i].least + (wide > least ? static_cast<int32_t>(static_cast<int64_t>(cells[i].w - cells[i].least) * std::max(tight - least, 0) / (wide - least)) : 0);
  }
  // The springs share what is left (as a Row shares it: by equal parts, none below its least width).
  int32_t springs = 0;
  for (size_t i = 0; i < n; ++i) springs += cells[i].spring && cells[i].on ? 1 : 0;
  int32_t free = room - total(false);
  for (size_t i = 0; i < n; ++i)
    if (cells[i].spring) free += cells[i].w;
  int32_t others = 0;  // the least widths of the springs still to come
  for (size_t i = 0; i < n; ++i)
    if (cells[i].spring) others += cells[i].w;
  int32_t x = left;
  for (size_t i = 0; i < n; ++i) {
    Cell& k = cells[i];
    Widget& c = child(i);
    if (!k.on) {
      pass.place(c, IRect{x, top, 0, 0});
      continue;
    }
    if (k.spring) {
      others -= k.w;
      const int32_t share = static_cast<int32_t>(std::llround(static_cast<double>(free) / springs));
      const int32_t w = std::max(k.w, std::min(share, free - others));
      free -= w;
      --springs;
      k.w = w;
    }
    const int32_t ch = c.height().kind == SizeKind::Fixed ? pass.px(c.height().value) : h;
    pass.place(c, IRect{x, top + (h - ch) / 2, k.w, ch});
    x += k.w + gap;
  }
}

void ControlBar::refreshDocument() {
  const doc::Project& p = *ctx_.doc();
  if (const doc::TrackId t = ctx_.selectedTrack(); t.valid() && !doc::findTrackPtr(p, t)) refreshTuningChip();  // deleted
  if (lockEnvelopes_->on() != p.lockEnvelopes) lockEnvelopes_->setOn(p.lockEnvelopes);  // LK.1 (undo, a load)
  const bool timelineChanged = p.timeline.get() != timeline_;
  if (timelineChanged) {
    timeline_ = p.timeline.get();
    if (!tempo_->inGesture()) tempo_->setValue(p.timeline->tempo.front().bpm);
    const TimeSignature sig = p.timeline->signatures.front().sig;
    if (!sigNum_->inGesture()) sigNum_->setValue(sig.numerator);
    if (!sigDen_->inGesture()) sigDen_->setValue(denominatorIndex(sig.denominator));
  }
  if (timelineChanged || !loopShownValid_ || !(p.loop == loopShown_)) {
    loopShown_ = p.loop;
    loopShownValid_ = true;
    loop_->setOn(p.loop.enabled);
    if (!loopStart_->inGesture()) {
      loopStart_->setValue(static_cast<double>(p.loop.start / kSixteenth));
      loopStart_->setSpec(loopStart_->spec());  // re-format: the signature may have changed
    }
    if (!loopLength_->inGesture()) {
      loopLength_->setValue(static_cast<double>((p.loop.end - p.loop.start) / kSixteenth));
      loopLength_->setSpec(loopLength_->spec());
    }
    if (!ctx_.playing()) position_->setText(formatPosition(p.timeline->sigMap, ctx_.startMarker()));
  }
  metronome_->setOn(p.record.metronome);  // T6.6
  automationArm_->setOn(p.record.automationArm);  // AR.1
}

std::string ControlBar::positionText(const PlayheadSnapshot& ph) const {
  if (ph.countingIn && ph.countInBeatsPerBar != 0 && ph.countInBeats != 0) {  // T6.6: "-1. 3. 1" (bars to go)
    const uint32_t bpb = ph.countInBeatsPerBar, beat = std::min(ph.countInBeat, ph.countInBeats - 1);
    const uint32_t bars = ph.countInBeats / bpb, bar = beat / bpb;
    char buf[48];
    std::snprintf(buf, sizeof buf, "-%u. %u. 1", bars - bar, beat % bpb + 1);
    return buf;
  }
  return formatPosition(ctx_.doc()->timeline->sigMap, ph.playing ? ph.tick : ctx_.startMarker());
}

void ControlBar::openMetronomeMenu() {  // T6.6
  ViewContext* c = &ctx_;
  const doc::RecordSettings cur = ctx_.doc()->record;
  auto set = [c](auto edit) {
    return [c, edit] {
      doc::RecordSettings r = c->doc()->record;
      edit(r);
      if (Status s = c->store().dispatch(doc::SetRecordSettings{r}); !s) c->setStatus("Metronome: " + s.error().message);
    };
  };
  std::vector<MenuItem> items;
  for (const uint8_t bars : {uint8_t{0}, uint8_t{1}, uint8_t{2}, uint8_t{4}}) {
    const std::string label =
        bars == 0 ? std::string("Count-In: None") : "Count-In: " + std::to_string(bars) + (bars == 1 ? " Bar" : " Bars");
    MenuItem it = MenuItem::item(label, set([bars](doc::RecordSettings& r) { r.countInBars = bars; }));
    it.checked = cur.countInBars == bars;
    items.push_back(std::move(it));
  }
  items.push_back(MenuItem::sep());
  for (const float db : {-18.0f, -12.0f, -6.0f, 0.0f}) {
    char label[32];
    std::snprintf(label, sizeof label, "Level %.0f dB", static_cast<double>(db));
    MenuItem it = MenuItem::item(label, set([db](doc::RecordSettings& r) { r.metronomeDb = db; }));
    it.checked = cur.metronomeDb == db;
    items.push_back(std::move(it));
  }
  items.push_back(MenuItem::sep());
  MenuItem cue = MenuItem::item("Play on Cue Output", set([](doc::RecordSettings& r) { r.metronomeCue = !r.metronomeCue; }));
  cue.checked = cur.metronomeCue;
  items.push_back(std::move(cue));
  (void)openContextMenu(*metronomeMenu_,
                        {static_cast<float>(metronome_->rect().x), static_cast<float>(metronomeMenu_->rect().bottom())},
                        std::move(items));
}

void ControlBar::refreshTransport() {
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  play_->setOn(ph.playing && !ph.countingIn);
  record_->setOn(ph.countingIn || ph.recording);  // T6.6; T6.7
  position_->setText(positionText(ph));
  if (ph.playing && timer_ == 0) schedulePositionTimer(ph.tick, ph.jumpsIn);
  if (!ph.playing && timer_ != 0) {
    cancelTimer(timer_);
    timer_ = 0;
  }
}

// While playing, the position display changes once per sixteenth and when a loop goes round: wake in the frame that shows
// that (within 100 ms, so tempo changes are picked up), never per frame.
void ControlBar::schedulePositionTimer(Ticks tick, double jumpsIn) {
  const TempoMap& tm = ctx_.doc()->timeline->tempoMap;
  const Ticks next = (tick >= 0 ? tick / kSixteenth + 1 : -((-tick) / kSixteenth)) * kSixteenth;
  const double dt = tm.ticksToSeconds(next) - tm.ticksToSeconds(tick);
  timer_ = requestFrameTimer(std::min({dt, jumpsIn, 0.1}) + 0.0001);
}

void ControlBar::onTimer(uint32_t id) {
  if (id != timer_) return;
  timer_ = 0;
  const PlayheadSnapshot ph = ctx_.transport().shownPlayhead();
  if (!ph.playing) {
    refreshTransport();
    return;
  }
  position_->setText(positionText(ph));
  record_->setOn(ph.countingIn || ph.recording);  // T6.6; T6.7
  play_->setOn(!ph.countingIn);
  schedulePositionTimer(ph.tick, ph.jumpsIn);
}

void ControlBar::paint(PaintContext& ctx) {
  const Theme* th = ctx.res.theme;
  if (!th) return;
  const IRect r = rect();
  // Live's transport bar is the window colour with panel-coloured fields (Q107.1 option B, T3.x-fix-look).
  ctx.dl.addRectFilled(r.toRect(), th->surface.background);
}

}  // namespace pq::views::shell
