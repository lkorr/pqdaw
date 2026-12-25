#include "highlight_readout.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <utility>

#include "../common/paint.h"
#include "../meta/stereo_ribbon.h"
#include "added_sign.h"
#include "on_screen.h"
#include "pq/core/grid.h"
#include "pq/document/model.h"
#include "pq/views/mixer/mixer.h"
#include "turn_view.h"

namespace pq::views::visualizer {

using namespace pq::ui;
using dsp::PrintStore;

namespace {

// logical px
constexpr float kCardW = 300.0f, kPad = 10.0f, kTitleH = 18.0f, kLineH = 15.0f, kRowH = 18.0f, kGapY = 5.0f, kSwatch = 9.0f;
constexpr float kNameX = 16.0f, kNameW = 64.0f, kLongNameW = 146.0f, kLeastNameW = 40.0f, kNameGap = 6.0f, kPercentW = 40.0f, kBelowW = 50.0f, kEqW = 28.0f, kBarH = 6.0f, kBeside = 10.0f;
constexpr float kSoloW = 22.0f, kFootGap = 3.0f, kFootH = 18.0f, kBox = 10.0f;  // VS.19: the S and what is after it; the row of "Show only soloed"
constexpr std::string_view kShows = "Show only soloed", kOfAll = "% of all tracks";
constexpr Rgba kBack = rgba(18, 20, 26, 240), kEdge = rgba(255, 255, 255, 40), kInk = rgba(255, 255, 255, 235), kSoft = rgba(255, 255, 255, 165), kFaint = rgba(255, 255, 255, 90);
constexpr Rgba kWarn = rgba(240, 180, 70, 255);
constexpr const char* kDash = " \xE2\x80\x93 ";

std::string hzRange(float lo, float hi) {
  char buf[48];
  auto k = [](float f) { return static_cast<double>(f) / 1000.0; };
  if (hi < 999.5f) std::snprintf(buf, sizeof buf, "%.0f%s%.0f Hz", static_cast<double>(lo), kDash, static_cast<double>(hi));
  else if (lo >= 999.5f) std::snprintf(buf, sizeof buf, "%.3g%s%.3g kHz", k(lo), kDash, k(hi));
  else std::snprintf(buf, sizeof buf, "%.0f Hz%s%.3g kHz", static_cast<double>(lo), kDash, k(hi));
  return buf;
}

std::string noteName(float hz) {
  char buf[24];
  stereo::noteText(hz, buf, sizeof buf);
  const std::string_view s(buf);
  return std::string(s.substr(0, s.find(' ')));  // (without its cents)
}

std::string rulerText(const TimeSigMap& sigs, double tick) {
  char buf[kRulerLabelMaxChars];
  return {buf, formatRulerPosition(rulerPosition(sigs, std::max<Ticks>(0, std::llround(tick))), buf)};
}

// "Pad, Keys, Lead and 4 more"
std::string list(const std::vector<std::string_view>& names) {
  std::string out;
  constexpr size_t kMost = 3;
  for (size_t i = 0; i < std::min(names.size(), kMost); ++i) out += (i > 0 ? ", " : "") + std::string(names[i]);
  if (names.size() > kMost) out += " and " + std::to_string(names.size() - kMost) + " more";
  return out;
}

// The corner where a card covers least.
IRect inCorner(const IRect& g, int32_t w, int32_t h, const IRect& a) noexcept {
  IRect best{a.x, a.y, w, h};
  int64_t least = -1;
  for (const int32_t cx : {std::max(a.x, a.right() - w), a.x})
    for (const int32_t cy : {a.y, std::max(a.y, a.bottom() - h)}) {
      const IRect r{cx, cy, w, h}, over = intersect(r, g);
      const int64_t covers = over.empty() ? 0 : int64_t{over.w} * over.h;
      if (least < 0 || covers < least) least = covers, best = r;
    }
  return best;
}

}  // namespace

std::string barsOf(const TimeSigMap& sigs, std::span<const HighlightShape::Time> times) {
  std::string out;
  for (size_t i = 0; i < std::min<size_t>(times.size(), 2); ++i)
    out += (i == 0 ? "" : times.size() == 2 ? " and " : ", ") + rulerText(sigs, times[i].x0) + kDash + rulerText(sigs, times[i].x1);
  if (times.size() > 2) out += " and " + std::to_string(times.size() - 2) + " more";
  return out;
}

IRect placeCard(const IRect& g, int32_t w, int32_t h, const IRect& a, int32_t gap, CardSide& side) noexcept {
  auto in = [](int32_t v, int32_t lo, int32_t hi) { return std::clamp(v, lo, std::max(lo, hi)); };
  const int32_t x = in(g.x, a.x, a.right() - w), y = in(g.y, a.y, a.bottom() - h);
  auto at = [&](CardSide s) -> IRect {
    switch (s) {
      case CardSide::Right: return {g.right() + gap, y, w, h};
      case CardSide::Left: return {g.x - gap - w, y, w, h};
      case CardSide::Below: return {x, g.bottom() + gap, w, h};
      default: return {x, g.y - gap - h, w, h};
    }
  };
  auto fits = [&](const IRect& r) { return r.x >= a.x && r.y >= a.y && r.right() <= a.right() && r.bottom() <= a.bottom(); };
  if (side != CardSide::None && fits(at(side))) return at(side);
  for (const CardSide s : {CardSide::Right, CardSide::Left, CardSide::Below, CardSide::Above})
    if (fits(at(s))) {
      side = s;
      return at(s);
    }
  side = CardSide::None;
  return inCorner(g, w, h, a);
}

IRect placeBeside(const IRect& g, int32_t w, int32_t h, const IRect& a, int32_t gap, const IRect& card, bool drags, CardSide& side) noexcept {
  const auto in = [&](int32_t x, int32_t y) { return IRect{std::clamp(x, a.x, std::max(a.x, a.right() - w)), std::clamp(y, a.y, std::max(a.y, a.bottom() - h)), w, h}; };
  const auto room = [&](CardSide s) {  // that is left there beside the card
    switch (s) {
      case CardSide::Right: return a.right() - g.right() - w;
      case CardSide::Left: return g.x - a.x - w;
      case CardSide::Below: return a.bottom() - g.bottom() - h;
      case CardSide::Above: return g.y - a.y - h;
      default: return -1;
    }
  };
  if (side == CardSide::None && drags && !card.empty()) return in(card.x, card.y);
  if (side == CardSide::None || (room(side) < 0 && !drags)) {
    side = CardSide::None;
    int32_t most = -1;
    for (const CardSide s : {CardSide::Right, CardSide::Left, CardSide::Below, CardSide::Above})
      if (room(s) > most) most = room(s), side = s;
  }
  if (side == CardSide::None) return inCorner(g, w, h, a);
  // Away from it by `by` to `by` + loose; along it, some of the two is side by side.
  const int32_t by = std::clamp(room(side), 0, gap), loose = 4 * gap;
  const auto along = [&](int32_t was, int32_t size, int32_t from, int32_t length) {
    const int32_t least = std::min({size, length, loose});
    return card.empty() ? from : std::clamp(was, from + least - size, from + length - least);
  };
  const auto off = [&](int32_t was, int32_t next, int32_t last) { return card.empty() ? next : std::clamp(was, std::min(next, last), std::max(next, last)); };
  switch (side) {
    case CardSide::Right: return in(off(card.x, g.right() + by, g.right() + by + loose), along(card.y, h, g.y, g.h));
    case CardSide::Left: return in(off(card.x, g.x - by - w, g.x - by - w - loose), along(card.y, h, g.y, g.h));
    case CardSide::Below: return in(along(card.x, w, g.x, g.w), off(card.y, g.bottom() + by, g.bottom() + by + loose));
    default: return in(along(card.x, w, g.x, g.w), off(card.y, g.y - by - h, g.y - by - h - loose));
  }
}

HighlightReadout::HighlightReadout(ViewContext& ctx, VisualizerPort& port, StereoPane& stereo, PrintPane& print)
    : Control("highlight"), ctx_(ctx), stereo_(stereo), print_(print), songTool_(0.0, 1e18), stereoTool_(-1.0, 1.0), measure_(port), solo_(ctx) {
  setLayout(LayoutKind::Custom);
  setKeepsFocus(true);  // (Esc belongs to the picture under it)
  songTool_.onStart = [this] { touch(On::Song); };
  stereoTool_.onStart = [this] { touch(On::Stereo); };
  songTool_.onShape = [this] { shapeChanged(On::Song); };
  stereoTool_.onShape = [this] { shapeChanged(On::Stereo); };
  songTool_.onDone = [this] {
    fresh_ = true;
    rangeOfSong();
    ctx_.placeStart(std::max<Ticks>(0, std::llround(songTool_.shape().begins())));
    if (holdsSolo()) wantNumbers(false);  // (checkSolo)
  };
  songTool_.onClick = [this](const PointerEvent& e, HighlightPoint at) {
    if (songTool_.has() && !songTool_.shape().contains(at)) songTool_.clear();
    else if (songTool_.has()) touch(On::Song);
    ctx_.placeStart(print_.snapped(at.x, e.mods));
  };
  stereoTool_.onClick = [this](const PointerEvent&, HighlightPoint at) {
    if (!stereoTool_.has()) return;
    if (!stereoTool_.shape().contains(at)) stereoTool_.clear();
    else touch(On::Stereo);
  };
  stereoTool_.onDone = [this] {
    fresh_ = true;
    if (holdsSolo()) wantNumbers(false);
  };
  for (HighlightTool* t : {&songTool_, &stereoTool_})
    t->onFind = [this](const FindSettings& f, bool done) {
      setFind(f);
      if (onFind) onFind(f, done);
    };
  print_.setHighlight(&songTool_);
  stereo_.setHighlight(&stereoTool_);
  print_.onMapped = stereo_.onMapped = [this] {
    if (shape_ && on_ != On::None) requestFrame();  // (its view was hidden)
    reposition();
  };
  stereo_.onPlaying = [this] {
    live();
    wantNumbers(true);
  };
  viewSub_ = ctx.observe([this](uint32_t bits) {
    if ((bits & view_change::kKeyboard) != 0 && solo_.listened()) {
      damageCard();
      if (onSolo) onSolo();
      if (solo_.on()) requestFrame();  // (soloElsewhere)
    }
    if ((bits & view_change::kTransport) != 0) live();
    if ((bits & view_change::kTransport) != 0 && on_ == On::Stereo && !stereo_.playing()) wantNumbers(true);  // (the start marker's sound)
  });
  docSub_ = ctx.subscribe([this](const doc::StoreEvent& e) {
    if (solo_.heard()) damageCard();  // (first: whoever comes after asks solo())
    if (e.kind != doc::StoreEventKind::Reset) return;
    // Another project: what was drawn around is another song's.
    for (HighlightTool* t : {&songTool_, &stereoTool_}) {
      t->cancel();
      t->clear();
    }
  });
}

void HighlightReadout::setFind(const FindSettings& f) { songTool_.setFind(f), stereoTool_.setFind(f); }

int32_t HighlightReadout::px(float v) const noexcept { return static_cast<int32_t>(std::lround(v * (tree() != nullptr ? tree()->scale() : 1.0f))); }

void HighlightReadout::setSources(std::vector<Source> sources, doc::TrackId only, std::string within, bool cut) {
  if (sources == sources_ && only == only_ && within == within_ && cut == cut_) return;
  std::vector<HighlightMeasure::Source> measured;
  for (const Source& s : sources) measured.push_back({s.source, s.revision, s.still, s.silenced});
  // Only edited (every step of a fader that is dragged): the numbers stand until the next ones are there.
  const bool others = !std::equal(sources.begin(), sources.end(), sources_.begin(), sources_.end(), [](const Source& a, const Source& b) { return a.track == b.track && a.source == b.source; });
  // Who stays keeps his place among the rows.
  std::vector<uint32_t> order;
  for (const uint32_t i : order_)
    for (uint32_t k = 0; k < sources.size(); ++k)
      if (sources[k].track == sources_[i].track) order.push_back(k);
  order_ = std::move(order);
  sources_ = std::move(sources);
  only_ = only, within_ = std::move(within), cut_ = cut;
  if (others) {
    hover(-1);
    rows_.clear();
    if (solo_.on()) requestFrame();  // (soloElsewhere; whoever called is in the middle of telling everybody what is shown)
  }
  if (measure_.setSources(std::move(measured), others)) wantNumbers(true);
  write();
}

void HighlightReadout::setGains(std::span<const PrintPicture::Source> sources, RowGainPtr all, const PrintPicture::Chain& chain) {
  if (measure_.setGains(sources, std::move(all), chain)) wantNumbers(true);
}

InfoText HighlightReadout::info() const {
  const bool shows = ctx_.viewPrefs().visualizerSoloShows;
  if (part_ == Part::Solo && hover_ >= 0 && rows_[static_cast<size_t>(hover_)].source >= 0 &&
      sources_[static_cast<size_t>(rows_[static_cast<size_t>(hover_)].source)].track == kAddedTrack)
    return {kAddedSoloTitle, addedSoloHelp(true, shows)};
  if (part_ == Part::Solo)
    return {"Solo",
            std::string("Solos this track, to hear by itself what the number says; of a group, all that is in it. Click the next one to change over, the lit one to "
                        "end it; Ctrl-click solos several. It is the mixer's solo, for as long as the highlight is there: Esc, or a click beside it, brings back what "
                        "was soloed before. ") +
                (shows ? "The pictures show only what is soloed, the numbers stay." : "Only what you hear changes: the pictures and the numbers stay.")};
  if (part_ == Part::Shows)
    return {"Show Only Soloed",
            "On, a solo made here is seen too: the pictures and the names show only what you hear, as with a solo made in the mixer, and come back as they were "
            "with its end. Off, only what you hear changes. The rows and their percentages stay about all of them either way."};
  if (part_ == Part::Eq)
    return {"EQ",
            "Cuts what is highlighted, on this track: only in these bars or in the whole song, always or only when it gets loud. Each time takes 3 dB more. "
            "EQ Line shows the track alone, to draw on its EQ. The highlight stays where it is."};
  if (measure_.after())  // VS.12
    return {"Highlight",
            "Which tracks the highlighted sound comes from. The percentage is a track's share of the sound's energy in there, so turning down "
            "the first track helps most; the dB say how far each is below it. Counted after everything on the group or master track; Added is "
            "what the devices there put on top, such as reverb. Point at a row to see that track alone lit; click it to select the track and show "
            "only it, click again for all. S on a row solos it, EQ cuts the sound on that track. Shift + drag adds to the highlight. Esc, or a click beside "
            "it, takes it away."};
  return {"Highlight",
          "Which tracks the highlighted sound comes from. The percentage is a track's share of the sound's energy in there, so turning down "
          "the first track helps most; the dB say how far each is below it. Counted through the EQs as they are now, but before all else on the "
          "master track. Point at a row to see that track alone lit; click it to select the track and show only it, click again for all. "
          "S on a row solos it, EQ cuts the sound on that track. Shift + drag adds to the highlight. Esc, or a click beside it, takes it away."};
}

// ---- the highlights --------------------------------------------------------------------------------------------------------

void HighlightReadout::rangeOfSong() {
  const HighlightShape::Time t = songTool_.shape().time();  // (over a loop's end: up to there)
  constexpr double kColumn = static_cast<double>(PrintStore::kColumnTicks);
  const auto c0 = static_cast<int64_t>(std::floor(t.x0 / kColumn));
  stereo_.setRange(StereoPane::Columns{c0, std::max(c0 + 1, static_cast<int64_t>(std::ceil(t.x1 / kColumn)))});
}

void HighlightReadout::put(const HighlightShape& song, const HighlightShape& stereo, On on) {
  if (song == songTool_.shape() && stereo == stereoTool_.shape() && on == on_) return;
  songTool_.put(song);
  stereoTool_.put(stereo);
  if (songTool_.has()) rangeOfSong();
  touch(on != On::None && tool(on).has() ? on : songTool_.has() ? On::Song : stereoTool_.has() ? On::Stereo : On::None);
  if (on_ == On::None) return;
  fresh_ = true;
  if (solo_.on()) wantNumbers(false);  // (checkSolo)
}

void HighlightReadout::touch(On which) {
  if (std::exchange(on_, which) == which) return;
  fresh_ = true;
  hover(-1);
  rows_.clear();  // (they are about the other one)
  remarks_.clear();
  side_ = CardSide::None;
  order_.clear();
  measure_.forget();
  wantNumbers(true);
  reposition();
}

void HighlightReadout::shapeChanged(On which) {
  HighlightTool& t = which == On::Song ? songTool_ : stereoTool_;
  if (which == On::Song) {
    print_.holdView(t.has());
    if (!t.has() && !t.drawing()) stereo_.setRange(std::nullopt);
    if (on_ == On::Stereo) sound_ = true;
  }
  const bool gone = !t.has() && !t.drawing() && on_ == which;
  if (gone) {
    const On other = which == On::Song ? On::Stereo : On::Song;
    touch(tool(other).has() ? other : On::None);
  }
  live();
  wantNumbers(false);
  reposition();
  if (gone) letSolo();
}

void HighlightReadout::letSolo() {
  solo_.end();
  if (addedMine_ && onAdded) onAdded(false);
}

void HighlightReadout::setAdded(bool heard) {
  addedMine_ = addedMine_ && heard;
  if (std::exchange(added_, heard) == heard) return;
  damageCard();
  wantNumbers(false);  // (its row: staysRow)
}

// Around something else now: a solo goes on if one who is soloed is in there, too.
void HighlightReadout::checkSolo() {
  if (!fresh_ || shape_ || measure_.busy() || active().drawing() || (shares().rows.empty() && !sources_.empty())) return;
  fresh_ = false;
  if (std::none_of(shares().rows.begin(), shares().rows.end(), [&](const SourceShare& r) { return r.share >= kFold && holdsSolo(sources_[r.source].track); })) letSolo();
}

// The card is about others now (a group opened or closed in the names, a track moved into one): nobody in it is heard, and no S is
// lit. A soloed group that is opened goes on: its members are what is heard. No sources at all: another engine, they come back.
bool HighlightReadout::soloElsewhere() const {
  return !sources_.empty() && std::any_of(solo_.now().begin(), solo_.now().end(), [&](doc::TrackId t) { return solo_.made(t); }) &&
         std::all_of(sources_.begin(), sources_.end(), [&](const Source& s) { return s.silenced || doc::findTrackPtr(*ctx_.doc(), s.track) == nullptr; });
}

bool HighlightReadout::clear() {
  if (on_ == On::None || (on_ == On::Stereo && !stereo_.visible())) return false;  // (a hidden one in the song still says what time the image shows)
  (on_ == On::Song ? songTool_ : stereoTool_).clear();
  return true;
}

void HighlightReadout::viewsChanged() {
  const On other = on_ == On::Song ? On::Stereo : On::Song;
  if (on_ != On::None && !paneOf(on_).visible() && paneOf(other).visible() && tool(other).has()) touch(other);
  if (holdsSolo()) requestFrame();  // (this may be in the middle of a layout: onFrame)
  wantNumbers(true);
}

void HighlightReadout::printsChanged() { wantNumbers(true); }

void HighlightReadout::wantNumbers(bool sound) {
  shape_ = true;
  sound_ = sound_ || sound;
  if (on_ != On::None) requestFrame();
}

// While it plays the numbers are looked at again from time to time.
void HighlightReadout::live() {
  const bool on = on_ != On::None && ctx_.transport().playhead().playing;
  if (on == (timer_ != 0)) return;
  if (!on) cancelTimer(std::exchange(timer_, 0));
  else timer_ = requestTimer(1.0 / kLive);
}

void HighlightReadout::onTimer(uint32_t id) {
  if (id != timer_) return;
  timer_ = 0;
  live();
  if (timer_ == 0 || !onScreen(paneOf(on_))) return;
  if (on_ == On::Stereo) wantNumbers(true);
  else if (!measure_.busy() && measure_.changed()) wantNumbers(false);
}

void HighlightReadout::onFrame(double now) {
  if (holdsSolo() && (on_ == On::None || !paneOf(on_).visible() || soloElsewhere())) letSolo();  // (nothing in the card to end it with)
  if (on_ == On::None || !active().has() || !onScreen(paneOf(on_))) return;  // (arrange, when it is again)
  if (on_ == On::Stereo) {
    if (std::exchange(sound_, false)) measure_.readSound(stereo_, now);
    if (!std::exchange(shape_, false)) return;
    measure_.weigh(stereoTool_.shape());
    write();
    checkSolo();
    return;
  }
  sound_ = false;
  if (!measure_.busy()) {
    if (!std::exchange(shape_, false)) return;
    measure_.begin(songTool_.shape());
  }
  if (measure_.step()) write(), checkSolo();
  if (measure_.busy() || shape_) requestFrame();
}

// ---- the texts -------------------------------------------------------------------------------------------------------------

std::optional<HighlightReadout::Place> HighlightReadout::place() const {
  if (on_ == On::None || !active().has()) return std::nullopt;
  const HighlightShape::Bounds& b = active().shape().bounds();
  const HighlightShape& song = songTool_.shape();
  Place out{static_cast<double>(dsp::sourceRowHz(static_cast<float>(b.row0))), static_cast<double>(dsp::sourceRowHz(static_cast<float>(b.row1))), {}};
  if (!songTool_.has()) return out;
  const HighlightShape::Time shown = song.time();  // (by the stereo image: rangeOfSong)
  for (const HighlightShape::Time& t : song.times()) {
    if (const double middle = 0.5 * (t.x0 + t.x1); on_ != On::Song && (middle < shown.x0 || middle > shown.x1)) continue;
    Place::Part part{t.x0, t.x1, out.lowHz, out.highHz};
    if (on_ == On::Song) {
      double lo = b.row1, hi = b.row0;
      song.outlines([&](std::span<const HighlightPoint> points) {
        HighlightShape::Bounds o{t.x1, t.x0, b.row1, b.row0};
        for (const HighlightPoint& p : points) o = {std::min(o.x0, p.x), std::max(o.x1, p.x), std::min(o.row0, p.row), std::max(o.row1, p.row)};
        if (std::min(o.x1, t.x1) > std::max(o.x0, t.x0)) lo = std::min(lo, o.row0), hi = std::max(hi, o.row1);
      });
      if (hi > lo) part.lowHz = static_cast<double>(dsp::sourceRowHz(static_cast<float>(lo))), part.highHz = static_cast<double>(dsp::sourceRowHz(static_cast<float>(hi)));
    }
    out.parts.push_back(part);
  }
  return out;
}

std::vector<HighlightShape::Time> HighlightReadout::measured() const {
  const HighlightShape& song = songTool_.shape();
  if (on_ != On::Song) return {song.time()};  // (the stereo image shows one stretch, with what lies between two of them: rangeOfSong)
  return {song.times().begin(), song.times().end()};
}

void HighlightReadout::write() {
  if (on_ == On::None || !active().has()) {
    rows_.clear();
    reposition();
    return;
  }
  const HighlightShape::Bounds& b = active().shape().bounds();
  const float lo = dsp::sourceRowHz(static_cast<float>(b.row0)), hi = dsp::sourceRowHz(static_cast<float>(b.row1));
  range_ = hzRange(lo, hi);
  const std::string n0 = noteName(lo), n1 = noteName(hi);
  notes_ = n0 == n1 ? n0 : n0 + kDash + n1;
  const TimeSigMap& sigs = ctx_.doc()->timeline->sigMap;
  if (barsKnown()) when_ = "Bars " + barsOf(sigs, measured());
  else if (stereo_.playing()) when_ = "The last second";
  else when_ = "At the start marker, " + rulerText(sigs, static_cast<double>(ctx_.startMarker()));
  if (on_ == On::Stereo) {
    auto pan = [](double pos) { return formatPan(std::asin(std::clamp(pos, -1.0, 1.0)) * 2.0 / 3.14159265358979); };  // (as the image's pointer reads it)
    when_ += ",  " + pan(b.x0) + kDash + pan(b.x1);
  }
  if (!within_.empty()) when_ += ",  " + within_;
  writeRows(shares());
  writeRemarks(shares());
  damageCard();  // (the texts, if it stays where it is)
  reposition(true);
}

void HighlightReadout::writeRows(const HighlightShares& s) {
  const doc::TrackId pointed = hover_ >= 0 && rows_[static_cast<size_t>(hover_)].source >= 0 ? sources_[static_cast<size_t>(rows_[static_cast<size_t>(hover_)].source)].track : doc::TrackId{};
  const std::vector<Row> before = std::exchange(rows_, {});
  // VS.19: who is soloed here and has no row: he gets one.
  const auto addSoloed = [&](std::vector<uint32_t>& own) {
    for (uint32_t i = 0; i < sources_.size(); ++i)
      if (staysRow(sources_[i].track) && std::find(own.begin(), own.end(), i) == own.end()) own.push_back(i);
  };
  if (s.power > 0.0 && 10.0 * std::log10(s.power) >= static_cast<double>(kNothingDb)) {
    // Their order: by power; while the numbers move a row passes another one only when it is clearly louder, and none does
    // while one is pointed at.
    std::vector<const SourceShare*> by(sources_.size(), nullptr);
    for (const SourceShare& r : s.rows) by[r.source] = &r;
    auto power = [&](uint32_t i) { return by[i] != nullptr ? by[i]->power : 0.0; };
    for (const SourceShare& r : s.rows)
      if (std::find(order_.begin(), order_.end(), r.source) == order_.end()) order_.push_back(r.source);
    const bool moving = ctx_.transport().playhead().playing;
    if (!pointed.valid())
      for (size_t i = 1; i < order_.size(); ++i)
        for (size_t k = i; k > 0 && power(order_[k]) > (moving ? 1.15 : 1.0) * power(order_[k - 1]); --k) std::swap(order_[k], order_[k - 1]);
    const double loudest = s.rows.front().power;
    // Small ones, and what there is no room for, are the others; a single one is itself.
    const int32_t area = rect().h - px(2.0f * kPad + kTitleH + 4.0f * kLineH + 2.0f * kGapY + kFootGap + kFootH);
    const auto room = static_cast<size_t>(std::clamp(area / std::max(1, px(kRowH)), 2, static_cast<int32_t>(kMostRows)));
    std::vector<uint32_t> own, rest;
    if (pointed.valid())  // (the rows stay who they are, however quiet they get)
      for (const Row& r : before)
        if (r.source >= 0 && by[static_cast<size_t>(r.source)] != nullptr) own.push_back(static_cast<uint32_t>(r.source));
    const size_t kept = own.size();
    for (const uint32_t i : order_)
      if (power(i) > 0.0 && std::find(own.begin(), own.begin() + static_cast<ptrdiff_t>(kept), i) == own.begin() + static_cast<ptrdiff_t>(kept))
        (by[i]->share >= kFold && kept == 0 ? own : rest).push_back(i);
    if (kept == 0 && own.size() + (rest.empty() ? 0 : 1) > room) {
      const size_t keep = room - 1;
      rest.insert(rest.begin(), own.begin() + static_cast<ptrdiff_t>(keep), own.end());
      own.resize(keep);
    }
    if (rest.size() == 1 && own.size() < room) own.push_back(rest.front()), rest.clear();
    addSoloed(own);
    std::erase_if(rest, [&](uint32_t i) { return std::find(own.begin(), own.end(), i) != own.end(); });
    for (size_t k = own.size(); k-- > 0 && own.size() + (rest.empty() ? 0 : 1) > room;)  // (the quiet ones make way)
      if (!staysRow(sources_[own[k]].track) && !(pointed.valid() && sources_[own[k]].track == pointed)) rest.push_back(own[k]), own.erase(own.begin() + static_cast<ptrdiff_t>(k));
    for (const uint32_t i : own) rows_.push_back({static_cast<int32_t>(i), sources_[i].name, {}, {}, by[i] != nullptr ? by[i]->share : 0.0f, by[i] != nullptr && by[i]->outdated > kTold});
    if (!rest.empty()) {
      Row o;
      o.name = std::to_string(rest.size()) + (rest.size() == 1 ? " other" : " others");
      for (const uint32_t i : rest) o.share += by[i]->share;
      rows_.push_back(std::move(o));
    }
    std::vector<float> parts;
    for (const Row& r : rows_) parts.push_back(r.share);
    std::vector<int> whole(parts.size());
    percents(parts, whole);
    for (size_t i = 0; i < rows_.size(); ++i) {
      rows_[i].percent = whole[i] == 0 ? "<1 %" : std::to_string(whole[i]) + " %";
      if (rows_[i].share <= 0.0f) {
        rows_[i].percent = "0 %";
        continue;
      }
      const double db = 10.0 * std::log10(std::max(1e-12, static_cast<double>(rows_[i].share) * s.power / loudest));
      char buf[24];
      if (std::fabs(db) < 0.05) std::snprintf(buf, sizeof buf, "0 dB");
      else if (db > 0.0) std::snprintf(buf, sizeof buf, "+%.*f dB", db < 9.95 ? 1 : 0, db);  // (the others together)
      else std::snprintf(buf, sizeof buf, "\xE2\x88\x92%.*f dB", db > -9.95 ? 1 : 0, -db);
      rows_[i].below = buf;
    }
  } else {
    std::vector<uint32_t> own;
    addSoloed(own);
    for (const uint32_t i : own) rows_.push_back({static_cast<int32_t>(i), sources_[i].name, "0 %", {}, 0.0f, false});
  }
  int now = -1;
  for (size_t i = 0; i < rows_.size(); ++i)
    if (pointed.valid() && rows_[i].source >= 0 && sources_[static_cast<size_t>(rows_[i].source)].track == pointed) now = static_cast<int>(i);
  if (now < 0 && hover_ >= 0) hover(-1);
  else hover_ = now;
}

void HighlightReadout::writeRemarks(const HighlightShares& s) {
  remarks_.clear();
  warned_ = false;
  const bool stereoLive = on_ == On::Stereo && stereo_.playing();
  if (s.rows.empty()) {
    if (sources_.empty()) remarks_.emplace_back("There is no track to listen to.");
    else if (stereoLive) remarks_.emplace_back("Listening\xE2\x80\xA6");
    return;
  }
  if (s.missing > 0.995f) {
    remarks_.emplace_back(2.0f * s.gaveUp > s.missing ? "It was played, but the memory for these pictures was full. Play it again."
                                                      : "Not played yet, so nothing is known about it. Play it once.");
    return;
  }
  std::vector<std::string_view> absent, gone, old;
  for (uint32_t i = 0; i < sources_.size(); ++i)
    for (const SourceShare& r : s.rows)
      if (r.source == i) {
        if (r.missing - s.missing > kTold) (2.0f * r.gaveUp > r.missing ? gone : absent).push_back(sources_[i].name);
        if (r.outdated > kTold) old.push_back(sources_[i].name);
      }
  if (std::all_of(rows_.begin(), rows_.end(), [](const Row& r) { return r.share <= 0.0f; })) remarks_.emplace_back(stereoLive ? "Nothing sounds here now." : "Nothing sounds here.");
  if (s.missing > kTold) {
    char buf[80];
    std::snprintf(buf, sizeof buf, 2.0f * s.gaveUp > s.missing ? "%.0f %% of this time is no longer in memory: play it again." : "%.0f %% of this time has not been played yet.",
                  static_cast<double>(100.0f * s.missing));
    remarks_.emplace_back(buf);
  }
  if (!absent.empty()) remarks_.push_back("Not heard here yet, so not counted: " + list(absent));
  if (!gone.empty()) remarks_.push_back("No longer in memory here, so not counted (play it again): " + list(gone));
  if (!old.empty()) remarks_.push_back("From before the last edit: " + list(old));
  if (cut_) remarks_.push_back("Only the first " + std::to_string(sources_.size()) + " tracks are counted.");
  warned_ = s.missing > kTold || !absent.empty() || !gone.empty() || !old.empty() || cut_;
  if (const double db = 10.0 * std::log10(std::max(1e-14, s.power)); !rows_.empty() && db < static_cast<double>(kQuietDb)) {
    char buf[64];
    std::snprintf(buf, sizeof buf, "Very quiet: \xE2\x88\x92%.0f dB in all.", -db);
    remarks_.emplace_back(buf);
  }
}

// ---- the card --------------------------------------------------------------------------------------------------------------

void HighlightReadout::arrange(LayoutPass&) {
  if (shape_ && on_ != On::None) requestFrame();
  reposition();
}

void HighlightReadout::damageCard() {
  if (UiTree* t = tree(); t != nullptr && !card_.empty() && visible()) t->damage().add(card_.toRect());
}

void HighlightReadout::reposition(bool numbers) {
  IRect now;
  const bool stereo = on_ == On::Stereo, drags = on_ != On::None && active().drawing(), begins = !std::exchange(drags_, drags) && drags;
  const TurnView* const land = !stereo && print_.turn().on() ? &print_.turn() : nullptr;
  const bool another = land != nullptr && begins && active().anew();
  if (another) side_ = CardSide::None;
  const bool there = on_ != On::None && active().has() && (stereo ? stereo_.visible() : print_.visible()) && (!rows_.empty() || !remarks_.empty()) && !rect().empty();
  if (there && land != nullptr && !land->laidOut()) return;  // (it says when it is)
  if (there) {
    const PlotMap m = stereo ? stereo_.plotMap() : print_.plotMap();
    const HighlightShape::Bounds& b = active().shape().bounds();
    const HighlightShape::Time t = active().shape().time();
    const auto x0 = static_cast<int32_t>(std::clamp(m.xOf(t.x0), -1e6f, 1e6f)), x1 = static_cast<int32_t>(std::clamp(m.xOf(t.x1), -1e6f, 1e6f));
    const auto y0 = static_cast<int32_t>(std::clamp(m.yOf(b.row1), -1e6f, 1e6f)), y1 = static_cast<int32_t>(std::clamp(m.yOf(b.row0), -1e6f, 1e6f));
    IRect region = intersect({x0, y0, x1 - x0 + 1, y1 - y0 + 1}, m.rect);
    if (region.empty() && holdsSolo() && !m.rect.empty())  // VS.19: scrolled out of sight, but what it solos is heard: the card waits at that edge
      region = {std::clamp(x0, m.rect.x, m.rect.right() - 1), std::clamp(y0, m.rect.y, m.rect.bottom() - 1), 1, 1};
    bool stays = false;
    if (land != nullptr) {
      const std::optional<IRect> lies = land->placeOf(active().shape());
      const bool plays = ctx_.transport().playhead().playing;
      stays = !card_.empty() && !drags && (lies ? plays && numbers : plays || holdsSolo());
      region = lies.value_or(holdsSolo() ? IRect{print_.rect().right() - 1, print_.rect().y, 1, 1} : IRect{});
    }
    if (!region.empty() || stays) {
      const IRect area = paint::inset(rect(), px(4.0f));
      const PaintResources* res = tree() != nullptr ? tree()->resources() : nullptr;
      auto measure = [&](std::string_view s) {
        return res != nullptr && res->text != nullptr && res->uiFonts != nullptr ? res->text->measure(res->uiFonts->small, s) : px(6.5f * static_cast<float>(s.size()));
      };
      // As wide as the longest name wants, whoever has a row just now: it does not change while the numbers do.
      nameW_ = px(kNameW);
      for (const Source& s : sources_) nameW_ = std::max(nameW_, measure(s.name) + px(kNameGap));
      nameW_ = std::min(nameW_, px(kLongNameW));
      const int32_t wanted = px(kCardW) + nameW_ - px(kNameW), w = std::min(wanted, area.w);
      nameW_ = std::max(px(kLeastNameW), nameW_ - (wanted - w));  // (they give way first)
      showsW_ = px(kBox + 6.0f) + measure(kShows);
      // The remarks, broken into lines.
      lines_.clear();
      const int32_t wide = w - px(2.0f * kPad) - (warned_ ? px(kNameX) : 0);
      for (const std::string& r : remarks_) {
        std::string line;
        for (size_t i = 0; i < r.size();) {
          const size_t end = std::min(r.find(' ', i), r.size());
          const std::string word = r.substr(i, end - i);
          if (!line.empty() && measure(line + " " + word) > wide) lines_.push_back(std::exchange(line, word));
          else line += (line.empty() ? "" : " ") + word;
          i = end + 1;
        }
        lines_.push_back(std::move(line));
      }
      auto high = [&] {
        return 2 * px(kPad) - px(2.0f) + px(kTitleH) + px(kLineH) + (rows_.empty() ? 0 : px(kGapY) + static_cast<int32_t>(rows_.size()) * px(kRowH) + px(kFootGap) + px(kFootH)) +
               (lines_.empty() ? 0 : px(kGapY) + static_cast<int32_t>(lines_.size()) * px(kLineH));
      };
      while (!lines_.empty() && high() > area.h) lines_.pop_back();  // a small window: never out of it
      const int32_t h = std::min(high(), area.h);
      if (stays) now = {std::clamp(card_.x, area.x, area.right() - w), std::clamp(side_ == CardSide::Above ? card_.bottom() - h : card_.y, area.y, area.bottom() - h), w, h};
      else if (land != nullptr) now = placeBeside(region, w, h, area, px(kBeside), another ? IRect{} : card_, drags, side_);
      else now = placeCard(region, w, h, area, px(kBeside), side_);
    }
  }
  if (now == card_) return;
  damageCard();
  card_ = now;
  damageCard();
  if (card_.empty()) hover(-1);
}

IRect HighlightReadout::rowRect(size_t i) const noexcept {
  return {card_.x + 1, card_.y + px(kPad) - px(1.0f) + px(kTitleH) + px(kLineH) + px(kGapY) + static_cast<int32_t>(i) * px(kRowH), card_.w - 2, px(kRowH)};
}

bool HighlightReadout::isTrack(size_t i) const noexcept {
  return rows_[i].source >= 0 && doc::findTrackPtr(*ctx_.doc(), sources_[static_cast<size_t>(rows_[i].source)].track) != nullptr;
}

IRect HighlightReadout::eqRect(size_t i) const noexcept { return isTrack(i) ? lastButton(i) : IRect{}; }

IRect HighlightReadout::lastButton(size_t i) const noexcept {
  const IRect r = rowRect(i);
  const int32_t h = std::min(r.h, px(15.0f));
  return {card_.right() - px(kPad) - px(kEqW - 6.0f), r.y + (r.h - h) / 2, px(kEqW - 6.0f), h};
}

IRect HighlightReadout::soloRect(size_t i) const noexcept {
  if (rows_[i].source < 0) return {};  // (the others)
  const doc::TrackId t = sources_[static_cast<size_t>(rows_[i].source)].track;
  if (t != kAddedTrack && doc::findTrackPtr(*ctx_.doc(), t) == nullptr) return {};
  const IRect r = rowRect(i);  // (left of the EQ button's place, which a row that is no track may leave empty)
  const int32_t h = std::min(r.h, px(15.0f));
  return {card_.right() - px(kPad) - px(kEqW - 6.0f) - px(kSoloW), r.y + (r.h - h) / 2, px(kSoloW - 4.0f), h};
}

// (Its room is there with the first row: nothing moves when it comes or goes.)
IRect HighlightReadout::showsRect() const noexcept {
  for (size_t i = 0; i < rows_.size(); ++i)
    if (!soloRect(i).empty()) return {card_.x + px(kPad), rowRect(rows_.size()).y + px(kFootGap), std::min(showsW_, card_.w - 2 * px(kPad)), px(kFootH)};
  return {};
}

HighlightReadout::Part HighlightReadout::partAt(int row, Vec2 p) const noexcept {
  if (row < 0) return showsRect().contains(p) ? Part::Shows : Part::Row;
  return soloRect(static_cast<size_t>(row)).contains(p) ? Part::Solo : eqRect(static_cast<size_t>(row)).contains(p) ? Part::Eq : Part::Row;
}

int HighlightReadout::hit(Vec2 p) const noexcept {
  for (size_t i = 0; i < rows_.size(); ++i)
    if (rows_[i].source >= 0 && rowRect(i).contains(p)) return static_cast<int>(i);
  return -1;
}

void HighlightReadout::hover(int row, Part part) {
  if (std::exchange(part_, part) != part) damageCard(), infoChanged();
  if (row == hover_) return;
  hover_ = row;
  damageCard();
  if (onHover) onHover(row >= 0 ? sources_[static_cast<size_t>(rows_[static_cast<size_t>(row)].source)].track : doc::TrackId{});
}

void HighlightReadout::onHoverChanged(bool hovered) {
  if (!hovered) hover(-1);
}

Cursor HighlightReadout::cursorAt(Vec2 p) const { return hit(p) >= 0 || partAt(-1, p) == Part::Shows ? Cursor::Pointer : Cursor::Arrow; }

bool HighlightReadout::panBegin(Vec2 pos) { return print_.visible() && print_.rect().contains(pos) && print_.panBegin(pos); }

bool HighlightReadout::onPointer(const PointerEvent& e) {
  if (e.type == PointerType::Wheel) {
    if (print_.visible() && print_.rect().contains(e.pos)) print_.wheel(e);
    return true;
  }
  if (e.type == PointerType::Down && e.button == PointerButton::Middle) return false;  // (panBegin)
  if (e.type == PointerType::Move) {
    const int i = hit(e.pos);
    hover(i, partAt(i, e.pos));
    return true;
  }
  if (e.type == PointerType::Down && e.button == PointerButton::Left) {
    const int i = hit(e.pos);
    const Part part = partAt(i, e.pos);
    const doc::TrackId track = i >= 0 ? sources_[static_cast<size_t>(rows_[static_cast<size_t>(i)].source)].track : doc::TrackId{};
    if (part == Part::Solo && track == kAddedTrack) {
      const bool on = !added_;
      if (onAdded) onAdded(on);
      addedMine_ = on && added_;
    } else if (part == Part::Solo) {  // (every press is one, however quick)
      solo_.press(track, (e.mods & mod::kCtrl) != 0);
    } else if (part == Part::Shows) {
      ViewPrefs p = ctx_.viewPrefs();
      p.visualizerSoloShows = !p.visualizerSoloShows;
      ctx_.setViewPrefs(p);
      damageCard();
      if (onSolo) onSolo();
    } else if (i >= 0 && e.clickCount < 2) {
      const IRect eq = eqRect(static_cast<size_t>(i));
      if (part == Part::Eq && onEq) onEq(track, {static_cast<float>(eq.right()), static_cast<float>(eq.y)});
      if (part != Part::Eq && onPick) onPick(track);
    }
  }
  return true;  // (nothing under the card gets a press)
}

void HighlightReadout::paint(PaintContext& ctx) {
  if ((shape_ || sound_) && on_ != On::None) requestFrame();  // (the application was minimised: on_screen.h)
  const IRect r = card_;
  if (r.empty() || ctx.res.uiFonts == nullptr || ctx.res.theme == nullptr || intersect(r, ctx.clip).empty()) return;
  DrawList& dl = ctx.dl;
  dl.pushClip(r.toRect());
  const ThemeFonts& f = *ctx.res.uiFonts;
  const int32_t pad = px(kPad), right = r.right() - pad;
  paint::box(dl, r, static_cast<float>(px(4.0f)), kBack, kEdge);
  int32_t y = r.y + pad - px(1.0f);
  const int32_t title = paint::text(ctx, f.bodyStrong, {r.x, y, r.w, px(kTitleH)}, range_, kInk, TextAlign::Left, pad, pad);
  paint::text(ctx, f.small, {r.x, y, r.w, px(kTitleH)}, notes_, kSoft, TextAlign::Right, pad + title + pad, pad);
  y += px(kTitleH);
  paint::text(ctx, f.small, {r.x, y, r.w, px(kLineH)}, when_, kSoft, TextAlign::Left, pad, pad);
  y += px(kLineH);
  const float mid = 0.5f * static_cast<float>(active().shape().bounds().row0 + active().shape().bounds().row1) / static_cast<float>(kRows);
  for (size_t i = 0; i < rows_.size(); ++i) {
    const Row& row = rows_[i];
    const IRect at = rowRect(i);
    const Source* s = row.source >= 0 ? &sources_[static_cast<size_t>(row.source)] : nullptr;
    const bool alone = only_.valid() && s != nullptr && s->track == only_, off = only_.valid() && !alone, hovered = hover_ == static_cast<int>(i);
    if (alone || hovered) dl.addRectFilled(at.toRect(), rgba(255, 255, 255, hovered ? 30 : 20));
    const auto inkOf = [&](bool outdated) { return setAlpha(packed(rgbOf(shade(rampAt(s->colour, mid), outdated, false))), off ? 0.4f : 1.0f); };
    const Rgba colour = s != nullptr ? inkOf(row.outdated) : kFaint;  // (of the bar: an outdated one is dull; its square is the list's)
    const Rgba ink = off ? kSoft : kInk;
    const int32_t q = px(kSwatch), x = r.x + pad;
    if (s != nullptr) dl.addRectFilled(IRect{x, at.y + (at.h - q) / 2, q, q}.toRect(), inkOf(false));
    const int32_t nameX = x + px(kNameX), percentR = right - px(kEqW) - px(kSoloW) - px(kBelowW), barX = nameX + nameW_, barR = percentR - px(kPercentW);
    if (s != nullptr) {
      if (const IRect eq = eqRect(i); !eq.empty()) {
        const bool on = hovered && part_ == Part::Eq;
        paint::box(dl, eq, static_cast<float>(px(3.0f)), rgba(255, 255, 255, on ? 60 : hovered ? 34 : 16), rgba(255, 255, 255, on ? 90 : 36));
        paint::text(ctx, f.small, eq, "EQ", on ? kInk : kSoft, TextAlign::Center);
      }
      if (const IRect solo = soloRect(i); !solo.empty()) {  // lit as the mixer's
        const bool lit = s->track == kAddedTrack ? added_ : solo_.soloed(s->track), over = hovered && part_ == Part::Solo;
        const Rgba fill = ctx.res.theme->mixer.soloOn;
        paint::box(dl, solo, static_cast<float>(px(3.0f)), lit ? (over ? paint::hoverOf(fill) : fill) : rgba(255, 255, 255, over ? 60 : hovered ? 34 : 16), lit ? fill : rgba(255, 255, 255, over ? 90 : 36));
        paint::text(ctx, lit ? f.bodyStrong : f.small, solo, "S", lit ? ctx.res.theme->mixer.activatorText : over ? kInk : kSoft, TextAlign::Center, 0, 0);
      }
    }
    paint::text(ctx, f.small, {nameX, at.y, nameW_ - px(kNameGap), at.h}, row.name, ink, TextAlign::Left);
    if (barR > barX) {
      const int32_t h = px(kBarH), top = at.y + (at.h - h) / 2;
      dl.addRectFilled(IRect{barX, top, barR - barX, h}.toRect(), rgba(255, 255, 255, 16));
      const float w = std::max(1.0f, std::round(row.share * static_cast<float>(barR - barX)));
      dl.addRectFilled({static_cast<float>(barX), static_cast<float>(top), static_cast<float>(barX) + w, static_cast<float>(top + h)}, colour);
    }
    paint::text(ctx, f.numeric, {barR, at.y, percentR - barR, at.h}, row.percent, ink, TextAlign::Right);
    paint::text(ctx, f.numeric, {percentR, at.y, px(kBelowW), at.h}, row.below, kSoft, TextAlign::Right);
  }
  if (const IRect shows = showsRect(); !shows.empty()) {
    const bool on = ctx_.viewPrefs().visualizerSoloShows, over = part_ == Part::Shows;
    const int32_t q = px(kBox);
    const IRect box{shows.x, shows.y + (shows.h - q) / 2, q, q};
    paint::box(dl, box, static_cast<float>(px(2.0f)), on ? ctx.res.theme->mixer.soloOn : rgba(255, 255, 255, over ? 34 : 10), on ? ctx.res.theme->mixer.soloOn : rgba(255, 255, 255, over ? 130 : 80));
    if (on) dl.addRectFilled(paint::inset(box, px(3.0f)).toRect(), ctx.res.theme->mixer.activatorText);
    paint::text(ctx, f.small, {shows.x + px(kBox + 6.0f), shows.y, shows.w, shows.h}, kShows, on || over ? kInk : kSoft, TextAlign::Left);
    if (on && (solo_.on() || added_)) paint::text(ctx, f.small, {shows.right(), shows.y, right - shows.right(), shows.h}, kOfAll, kSoft, TextAlign::Right, px(kNameGap), 0);
  }
  if (!rows_.empty()) y += px(kGapY) + static_cast<int32_t>(rows_.size()) * px(kRowH) + px(kFootGap) + px(kFootH);
  if (!lines_.empty()) y += px(kGapY);
  if (warned_ && !lines_.empty()) {
    // A small sign before them.
    const float cx = static_cast<float>(r.x + pad) + 0.5f * static_cast<float>(px(kSwatch)), cy = static_cast<float>(y) + 0.5f * static_cast<float>(px(kLineH)), h = static_cast<float>(px(4.5f));
    dl.addTriangleFilled({cx, cy - h}, {cx + 1.1f * h, cy + 0.9f * h}, {cx - 1.1f * h, cy + 0.9f * h}, kWarn);
  }
  for (const std::string& line : lines_) {
    paint::text(ctx, f.small, {r.x, y, r.w, px(kLineH)}, line, kSoft, TextAlign::Left, pad + (warned_ ? px(kNameX) : 0), pad);
    y += px(kLineH);
  }
  dl.popClip();
}

}  // namespace pq::views::visualizer
