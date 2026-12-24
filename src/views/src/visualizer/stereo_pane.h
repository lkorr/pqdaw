#pragma once

// VS.2: the Visualizer's stereo image: every shown source as a ribbon of its own colour, at its pan ± its width over the
// log frequency axis (upwards), its level the opacity: the Stereo Image module's picture (meta/stereo_ribbon.h: the
// mapping, the frame, the ribbons), one per track in one image.
//
//   playing    each source's newest analysed column (VisualizerPort::newest), eased as the module eases (dsp::StereoEase). A
//              source that falls silent fades out.
//              (VS.19) A solo made in the highlight's card is only heard: who is silent because of it (setSilenced) is drawn from
//              its print, where the song is.
//   stopped    what is printed at the START MARKER, where Play begins: the mean over the first kMarkerColumns. A new place is
//              eased into in a few frames. Faded: printed before the track's last edit.
//   the EQs    stopped it is what would be played, as the spectrogram draws it (print_weights.h): the prints through the EQs as they are
//              now, the group's or the master's too, with After through their chain as it was measured. So an edit is seen at
//              once: the prints of whom it changes are added up again, at most once a frame, and nothing else ever is. While
//              playing it is what the tracks send out: their EQs are in that, what comes after the tracks is not, but for the faders of
//              the groups they are in (VS.34, PrintPicture::Source::over).
//   analysis   none of its own: a column's 384 rows become kPoints points. The analyser puts a partial into one or two
//              rows; for a ribbon to hold together each row fades out over its neighbours, kSpreadDb a point; where and how
//              wide it is is averaged further (kPlaceDb a point, kPlaceReach to each side), so the edges run and do not comb.
//              No neighbour counts for more than the sound at the point itself: a quiet mono one stays narrow beside a loud
//              wide one (12 dB under it, a third of an octave away, it was drawn half as wide).
//   accuracy   the first column of a sound after a pause puts it where it is, as wide as it is: dsp::fadePast()
//   levels     a range of its own (setResponse: floor, ceiling), tilted as the spectrogram under it is (print_compose.h), and
//              an S-curve from the one to the other: the loud ones brighter and the quiet ones fainter at once (curve()).
//              Opacity ends at the top, so the loudest gain lightness (RibbonStack::Ribbon::shine).
//   response   how fast it follows and those levels: the user's (ViewPrefs), set in a card (response_card.h) that the
//              button at the bottom right or a right click asks for (onAdjust)
//   axis       at the left, the spectrogram's own (freq_axis.h), so the two stand in line; always 20 Hz to 20 kHz
//   highlight  (VS.3) the same gesture as in the spectrogram, in pan × frequency (setHighlight, highlight_tool.h). What is
//              measured in it is what is drawn: a source's ribbon (slice()). While a stretch of the SONG is highlighted
//              (setRange) the stopped image is that stretch's mean, not the start marker's.
//   pointer    a line at its frequency with Hz, note, pan and the source under it
//   at most    RibbonStack::kMax (64) sources, the first ones: as many as the spectrogram (PrintPicture::setSources)
//
// UI thread. Frames: while playing at the readouts' pace (UiTree::requestReadoutTimer) and only while something sounds or fades;
// while stopped only until a new place is reached. Off the screen (on_screen.h) nothing; while playing it then asks four
// times a second whether it is back. Hidden by its switch not even that.

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../meta/faces.h"
#include "../meta/stereo_ribbon.h"
#include "pq/dsp/stereo.h"
#include "pq/ui/controls.h"
#include "pq/views/view_context.h"
#include "pq/views/visualizer_port.h"
#include "highlight.h"
#include "on_screen.h"
#include "plot_tool.h"
#include "pointer_box.h"
#include "print_compose.h"
#include "print_picture.h"
#include "print_weights.h"

namespace pq::views::visualizer {

class StereoPane final : public ui::Control {
public:
  static constexpr uint32_t kPoints = kRows / 2 + 1;  // each the two rows around it; the ends are the axis' ends
  static constexpr uint32_t kMarkerColumns = 8;       // 1/24 note: 83 ms at 120 BPM
  static constexpr uint32_t kSilencedColumns = 3;     // of a print, for a column of now: 31 ms at 120 BPM
  static constexpr float kSpreadDb = 7.0f, kPlaceDb = 3.0f;
  static constexpr uint32_t kPlaceReach = 7;
  static constexpr double kAway = 0.25;               // seconds between asking whether it is on the screen again
  static constexpr float kMinH = 80.0f;               // logical px
  static constexpr uint32_t kRangeColumns = 24;       // a range's mean is read from the finest level with no more than this
  static constexpr int64_t kRangePieces = 32;         // … and where an EQ moves in it, in so many pieces, each with its mean
  static_assert(kPoints == kPanPoints);
  using Columns = GridColumns;

  StereoPane(ViewContext& ctx, VisualizerPort& port);

  std::function<void()> onAway;  // while playing: it left the screen, or is back
  std::function<void(std::optional<uint32_t>)> onPointed;  // another source (its number) is under the pointer, or none

  // `all`, `chain`: PrintPicture::setAll, setChain: what is done to all of them together.
  void setSources(std::span<const PrintPicture::Source> sources, RowGainPtr all = nullptr, const PrintPicture::Chain& chain = {});
  // Who is shown though he is not heard just now (their numbers, in any order): while it plays, as they are printed there.
  void setSilenced(std::vector<uint32_t> sources) { silenced_ = std::move(sources); }
  // Something was printed while nothing plays (VisualizerPort::changed).
  void printsChanged();

  // Pan (−1 … +1, as power: (R − L) / (R + L)) and Hz ↔ device px, both ways.
  StereoImagePlot plot() const noexcept;

  // What stands in the pane instead of a picture.
  enum class Empty : uint8_t { No, NotPrinted, GivenUp, Silent };  // (GivenUp: it was printed, PrintStore::View::gaveUp)
  Empty empty() const noexcept { return empty_; }
  // The source drawn at p (its number), the uppermost of several.
  std::optional<uint32_t> sourceAt(ui::Vec2 p) const noexcept;
  // One source as it is drawn (tests, VS.3).
  struct Shown {
    float level = 0.0f, pos = 0.0f, width = 0.0f;  // opacity 0 … 1; −1 … +1; 0 … 1: half of the image's
    bool outdated = false;
  };
  Shown shown(uint32_t source, float hz) const noexcept;
  bool moving() const noexcept { return timer_ != 0; }

  // ---- how it follows the sound (VS.3) ----
  void setResponse(const VisualizerResponse& r);  // seen at once, playing or not
  const VisualizerResponse& response() const noexcept { return response_; }
  std::function<void(bool button)> onAdjust;  // the button, or a right click: the user wants to change it
  ui::Button& responseButton() const noexcept { return *button_; }
  // The opacity of a level that is `x` (0 … 1) of the way from the floor to the ceiling, with that contrast (%): monotonic, 0 at
  // 0, 1 at 1, ½ in the middle whatever the contrast, and from 0 on without a step or a corner (unless it is 0: a line).
  static float curve(float x, float contrast) noexcept;

  // ---- the highlight (VS.3) ----
  // Gets the pointer over the image first; x is the position, −1 … +1. Not owned; null: none.
  void setHighlight(PlotTool* tool);
  PlotMap plotMap() const noexcept;
  std::function<void()> onMapped;   // plotMap() is another one (while it is laid out)
  std::function<void()> onPlaying;  // playing() is another one
  bool cancelDrag();                // Esc; true: a gesture was cancelled
  // Stopped, it shows the mean of this stretch of the song (none: what the start marker is at).
  void setRange(std::optional<Columns> range);
  Columns shownTime() const noexcept;
  uint32_t printReads() const noexcept { return reads_; }  // tests: so often the prints were added up to show them
  bool playing() const noexcept { return playing_; }
  const PlayedLately& played() const noexcept { return played_; }  // on UiTree::now()'s clock; while playing()
  // A source over a stretch of the song as it is (or would be) drawn, its power the mean over all of the stretch: what was
  // not printed counts as silence.
  // Playing: so does what was not printed again since the store's stamp was `since` (0: all counts). `weight`: a factor for the power
  // of each of the kRows rows (null: 1); the ribbon stays where it is, which is drawn without it, but for `lean`, what is panned anew since
  // (PrintWeights::lean): what is heard from now on lies there too.
  void slice(const dsp::PrintStore::View& view, uint32_t source, Columns time, uint32_t since, const float* weight, float lean, PanSlice& out);
  // Stopped: through what is done to it now, source `i` of `weights` (the same sum as the one that is drawn).
  void slice(const dsp::PrintStore::View& view, uint32_t source, Columns time, PrintWeights& weights, size_t i, PanSlice& out);

  void arrange(ui::LayoutPass& pass) override;
  void paint(ui::PaintContext& ctx) override;
  bool onPointer(const ui::PointerEvent& e) override;
  void onFrame(double now) override;
  void onTimer(uint32_t id) override;
  bool onKey(const ui::KeyEvent& e) override;
  void onCaptureLost() override;
  ui::Cursor cursorAt(ui::Vec2 p) const override;

protected:
  void onHoverChanged(bool hovered) override;
  void onFocusChanged(bool) override {}

private:
  static constexpr uint32_t kPad = (kPoints + 7) & ~7u;
  using Curve = std::array<float, kPad>;
  struct Voice {
    PrintPicture::Source source;
    std::array<ui::Rgba, kPoints> colour{}, ridge{};
    alignas(32) Curve db{}, pos{}, width{}, level{};  // as drawn
    alignas(32) Curve dbTo{}, posTo{}, widthTo{};     // where it is going
    alignas(32) Curve power{}, heard{};               // while playing: how much that counts (StereoEase::Now)
    struct Past {
      alignas(32) Curve heard{}, meanPos{}, meanWidth{}, weightPos{}, weightWidth{};
    } past;                                           // and what came before it (StereoEase::Past)
    double column = std::numeric_limits<double>::quiet_NaN();  // the analysed column that is from (its centre)
    bool sounds = false;    // it is going to something
    bool drawn = false;     // some of it can be seen
    bool outdated = false;  // it shows a print older than the track's last edit
    uint32_t oldest = 0;    // the revision of what readPrint() found of it, the oldest one; 0: no sound
    bool read = false;      // stopped: that is what it is going to, as its EQs are now
    bool printed = false;   // … and there was something
    uint64_t lost = 0;      // … and these groups of 8 rows were cut away in it: faded (PrintWeights::lost)
    bool fadedAt(uint32_t point) const noexcept { return outdated || (lost >> std::min(point / 4, kRowGroups - 1) & 1u) != 0; }
  };
  struct Mean {
    alignas(32) std::array<float, kRows> power, side;  // Σ over the columns
    alignas(32) std::array<float, dsp::SourceColumn::kWidthCells> width, weight;
    double columns = 0.0;     // so many were printed
    uint32_t revision = 0;    // the oldest of them
    bool cells = false;       // there is sound in them
    uint64_t lost = 0;
  };
  float unit() const noexcept;
  int32_t axisW() const noexcept;  // device px
  void sumPrint(const dsp::PrintStore::View& view, uint32_t source, Columns time, uint32_t level, uint32_t since, Mean& m) const { m = {}, addPrint(view, source, time, level, since, nullptr, 0.0f, m); }
  // … on top of what `m` has, each row's power times `weight` (null: 1), and each cell moved to one side by `lean` (doc::SideGains).
  void addPrint(const dsp::PrintStore::View& view, uint32_t source, Columns time, uint32_t level, uint32_t since, const float* weight, float lean, Mean& m) const;
  // … all of the stretch, as it would sound now.
  void sumNow(const dsp::PrintStore::View& view, uint32_t source, Columns time, PrintWeights& weights, size_t i, Mean& m) const;
  void give(Mean& m, Columns time, const float* weight, PanSlice& out);  // slice()'s end
  // The sums as a mean over that many columns, times `over`; `heard`: as a column of now.
  void aimAt(Voice& v, Mean& m, double columns, bool heard = false, const doc::SideGains& over = {});
  static void leanOver(Mean& m, float by) noexcept;
  static void aroundOf(const float* cells, float* out) noexcept;
  void makeColours(Voice& v) const;
  void setLevels() noexcept;  // response_'s: tilt_, least_
  // `heard`: a column's (null: a print's, for glide()).
  void aim(Voice& v, const float* power, const float* side, const float* width, const float* heard);
  void silence(Voice& v) const noexcept;
  // Playing: one step of the ballistics.
  void follow(Voice& v, const dsp::StereoEase& ease) const noexcept;
  // Stopped: that part of the way to the print. Returns how far it moved, in what is seen of it (level, and place times level).
  float glide(Voice& v, float part) const noexcept;
  void relevel(Voice& v) const noexcept;  // db → what is seen of it
  void refreshTransport();
  void readPrint();        // stopped: every source's print at the marker is where it goes
  void catchUp();  // shown (again), laid out or only painted: what it missed, and it follows playback at once
  void listen();           // playing: the newest columns
  void settle();           // stopped: a step towards the print
  double elapsed() noexcept;
  void paintPointer(ui::PaintContext& ctx, ui::FacePainter& p, const StereoImagePlot& pm);
  void tellPointed();

  ViewContext& ctx_;
  VisualizerPort& port_;
  ui::Button* button_ = nullptr;
  VisualizerResponse response_;
  float floor_ = 0.0f, ceil_ = 0.0f;  // dB, response_'s as they are used: the ceiling over the floor
  // Per point: what is added to its level (dB) for that ceiling, and the power of a sound at the floor: less around it is silence.
  alignas(32) Curve tilt_{}, least_{};
  std::vector<Voice> voices_;
  std::vector<uint32_t> silenced_;
  PrintWeights weights_;  // of voices_
  stereo::RibbonStack stack_;
  std::vector<stereo::RibbonStack::Ribbon> ribbons_;
  bool playing_ = false;
  bool pending_ = true;  // the print is to be read again
  std::optional<Columns> readTime_;  // what the voices show was read for there (none: something else) …
  uint32_t readStamp_ = 0;           // … when the prints were this old
  uint32_t reads_ = 0;
  bool away_ = false;
  Ticks marker_ = -1;
  uint32_t timer_ = 0;
  double last_ = 0.0;
  Empty empty_ = Empty::No;
  std::optional<ui::Vec2> pointer_;
  std::optional<uint32_t> pointed_;
  PlotTool* highlight_ = nullptr;
  bool held_ = false, over_ = false;  // a press is the highlight's; it was cancelled, the rest of it is nobody's
  std::optional<Columns> range_;
  PlayedLately played_;
  Voice probe_;  // slice()'s
  ViewContext::Subscription viewSub_;
};

}  // namespace pq::views::visualizer
