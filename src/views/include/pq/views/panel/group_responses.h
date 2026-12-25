#pragma once

// EQ.4 (docs/plans/EQ.md "Displays (EQ.4)"): the analytic responses (doc::GroupResponse, pq/document/group_response.h)
// the `response` and `phase` displays draw, shared by every panel of a ViewContext.
//
//   lowering   EQ.4b: the APP'S OWN COMPILE (ViewContext::currentLowering: the playback link hands each compile's
//              doc::LoweredProject over, shared, no copy): nothing is lowered on the UI thread. After a structural
//              edit (ViewContext::structuralRevision: a band added, a Type / Stages / Mode literal, an undo of one) the
//              groups prepared before keep their responses (the displays keep drawing, their controls re-read from
//              the document) until the compile of the new structure arrives (view_change::kResponses); a group new in
//              the edit has none until then. Without an app (tests, scenes: !ViewContext::loweringProvided) one
//              doc::lower() of the document per structural revision, on the UI thread, the first time a display asks.
//              A knob turn, a drag, a typed value (param changes) never lowers or prepares again.
//   prepare    want(groups): the groups a display draws that are not prepared yet at this revision, prepared together
//              (GroupResponse::prepareMany: one inference per track patch, not one per group).
//   update     get(group): the response with its controls read from the current snapshot (GroupResponse::update, once
//              per snapshot per group); its stamp() tells a display whether its curve changed.
//   transfer   DY.3: a group's static transfer curve (doc::GroupTransfer, the `transfer` display), kept beside the
//              responses with the same lifetime: prepared the first time a display asks at a structural revision (its
//              own inference: a transfer display is one per panel, not 67), its controls re-read per snapshot, its curve
//              re-evaluated only when its stamp moves.
//   pace       IS.9: preparing is an inference of a track's whole patch, 5 to 10 ms in a large project, and a flight across the circuit
//              passes dozens of displays never drawn before. While its canvas zooms nothing new is prepared (Pace::None); after it what
//              waited, as far as it is still in view, comes in portions of kPortionMs a paint, at least one of them (Pace::Portion).
//              A display that waits keeps the curve it had.
//   fit        VS.45 (eqface_grid): a group that is one second-order section (a band: whatever circuit makes it) is evaluated at 8
//              frequencies spread over the caller's, and at the 3 about its pole; the section through 5 of them, checked at the others
//              (graph::fitSecondOrder, matches), gives the rest in closed form, on every grid asked for at the same values. What does
//              not match (more stages, a delay, a chain) is evaluated at every frequency.
//   series     VS.45: of a chain with independent channels the product of the members at rest is kept, so that a frame multiplies the
//              moving ones only.
//   ghost      bug-mod-ghost: the DRIVEN controls (doc::GroupEvaluator::driven: a wire, a lane, a mapping on them) are
//              held at the knob, or — while a ghost pass's target is in use (usePositions(t, true): its responses()) —
//              at their ghost positions (PanelTarget::ghostPosition: where live modulation has them now). The two are
//              cached apart (by stamp, which holds the live positions by value), so a display's solid curve and its
//              silhouette are each evaluated only when their own values move. sawGhost(): a get() since the last
//              clearSawGhost() read a driven control that has a ghost (the face then paints the display's ghost).
//
// UI thread only. Not RT code.

#include <algorithm>
#include <array>
#include <chrono>
#include <complex>
#include <deque>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "pq/document/group_response.h"
#include "pq/document/lower.h"
#include "pq/document/store.h"
#include "pq/graph/response_fit.h"

namespace pq::doc {
struct PaintEq;
}

namespace pq::views {

class ViewContext;
namespace panel {
class PanelTarget;  // pq/views/panel/element.h
}

class GroupResponses {
public:
  explicit GroupResponses(ViewContext& ctx);
  ~GroupResponses();
  GroupResponses(const GroupResponses&) = delete;
  GroupResponses& operator=(const GroupResponses&) = delete;

  // The groups a display is about to get(): those not prepared at this structural revision are prepared together. False: put off
  // (setPace): the display draws what it has, and is painted again.
  bool want(std::span<const doc::DeviceId> groups);
  // IS.9: how much is prepared from now on (see the file comment); the canvas sets it for its paint, and All after it.
  enum class Pace : uint8_t { All, Portion, None };
  static constexpr double kPortionMs = 2.0;
  void setPace(Pace p) noexcept { pace_ = p, portion_ = 0, portionMs_ = 0.0; }
  void setPortion(double ms) noexcept { portionMax_ = ms; }  // (tests: 0: one a paint)
  uint64_t putOffs() const noexcept { return putOffs_; }     // times something was put off so far
  uint64_t preparations() const noexcept { return preparations_; }  // tests: inferences made so far for want() and transfer()
  // `group`'s response at the current document's control values; null: none (no document or library, the group is not
  // lowered — switched off, folded away —, nothing reaches its In; why() says).
  doc::GroupResponse* get(doc::DeviceId group);
  std::string why(doc::DeviceId group) const;
  // H of `group` at frequencies `hz` (In channel i → Out channel j: graph::LinearResponse::evaluate's layout), cached per
  // group and `key` (the caller's name for `hz`: equal keys, equal frequencies; kKeys of them per group, least recently
  // used replaced) until its response changes (a structural revision, a control it reads) — the response and phase
  // areas share one evaluation, the delay area (EQ.4d: the grid shifted by ε) keeps its own beside it.
  // `version` is unique per evaluation (a display keeps what it derived from it until it changes). Null: no response.
  struct Curve {
    graph::ResponseKind kind = graph::ResponseKind::Unavailable;
    uint16_t in = 1, out = 1;
    std::vector<std::complex<double>> h;
    uint64_t version = 0;
    // SW.P4: square (in == out) with every off-diagonal entry exactly 0 at every point (independent channels: the
    // usual stereo band); a series of such members multiplies only the diagonals.
    bool diagonal = false;
    size_t points() const noexcept { return h.size() / (size_t{in} * out); }
    // H at point k from In channel i to Out channel j.
    std::complex<double> at(size_t k, uint16_t i = 0, uint16_t j = 0) const noexcept { return h[(k * in + i) * out + j]; }
  };
  const Curve* curve(doc::DeviceId group, std::span<const double> hz, uint64_t key);
  // The response of a SERIES of groups — each one's Out wired into the next one's In and nothing else (a chain of bands:
  // the caller checks the wires) — as the matrix product of their own curves at each point; a member marked in
  // `passes` (switched off: it passes its input through) without a response is the identity. Exact for any linear
  // members, and a drag re-evaluates only the member it moves (a 32-band chain evaluated whole costs ≈ 30× more).
  // Cached under (`name`, `key`) until a member's evaluation changes. Null: a member has no response (and does not pass), or
  // the members' channel counts do not chain.
  const Curve* series(doc::DeviceId name, std::span<const doc::DeviceId> members, std::span<const uint8_t> passes,
                      std::span<const double> hz, uint64_t key);
  // DY.3: `group`'s static transfer at the current document's control values (prepared on first use at this structural
  // revision); null: none.
  doc::GroupTransfer* transfer(doc::DeviceId group);
  // Its curve at In values `xs` (graph::StaticTransfer::evaluate's layout), cached per group until its transfer changes
  // (a structural revision, a control it reads) or `key` (the caller's name for xs), the point count or the rate do.
  // `version` is unique per evaluation. Null: no transfer, or it is put off (`late`: setPace).
  struct TransferCurve {
    graph::ResponseKind kind = graph::ResponseKind::Unavailable;
    uint16_t out = 1;
    std::vector<float> y;
    uint64_t version = 0;
  };
  const TransferCurve* transferCurve(doc::DeviceId group, std::span<const float> xs, uint64_t key, bool* late = nullptr);
  // Tests: transfer evaluations so far.
  uint64_t transferEvaluations() const noexcept { return transferEvaluations_; }
  // Tests: response evaluations so far (bug-mod-ghost: the solid curve and the silhouette are each evaluated only when
  // their own values move).
  uint64_t evaluations() const noexcept { return evaluations_; }
  // … and at how many frequencies a circuit was solved for them (VS.45: 11 for a band, not one per point).
  uint64_t solvedPoints() const noexcept { return solved_; }

  // bug-mod-ghost (see the file comment): whose ghost positions the driven controls read (null: none: the knobs), and
  // whether they are held there (a ghost pass) or at the knob. A target calls it in its responses(); release(t) when
  // `t` goes away (the next use sets it again).
  void usePositions(const panel::PanelTarget* t, bool ghost) noexcept {
    positions_ = t;
    ghost_ = ghost && t != nullptr;
  }
  void releasePositions(const panel::PanelTarget* t) noexcept {
    if (positions_ == t) usePositions(nullptr, false);
  }
  bool ghostMode() const noexcept { return ghost_; }
  bool sawGhost() const noexcept { return sawGhost_; }
  void clearSawGhost() noexcept { sawGhost_ = false; }
  // SW.P7: counts every read of a response or transfer (get, transfer and what goes through them): a group panel's
  // element that read one shows what may arrive or change outside its live key (a lowering, an evaluation), so the
  // panel draws it afresh each frame instead of replaying its recording.
  uint64_t uses() const noexcept { return uses_; }

  // The current document (null: none) and the rate the displays evaluate at.
  const doc::Snapshot& doc() const;
  std::span<const doc::ParamRef> overrides() const noexcept;  // VS.53: whose automation is off (ViewContext::automationOverrides)
  const std::vector<doc::PaintEq>& paintEqs(doc::TrackId track) const;  // VS.53: the EQs of a track of doc(), read once for all who ask (ViewContext::paintEqs)
  double sampleRate() const noexcept;
  // Tests: lowerings made here so far (one per structural revision a display asked at; none with the app's).
  uint32_t lowerings() const noexcept { return lowerings_; }
  // A structural edit's compile has not arrived yet (the entries are the previous structure's), or a frozen track's lowering.
  bool waiting() const noexcept { return waiting_ || std::any_of(alone_.begin(), alone_.end(), [](const Alone& a) { return a.asked != nullptr; }); }

  // VS.53: a frozen track that plays its render is not in the app's lowering. The app lowers it by itself (doc::lowerTrackAlone) when a
  // display asks for one of its groups: `ask` is called once while the track stays as it is, and its answer is given here (null: it does
  // not lower), later and on the UI thread.
  void setAskTrack(std::function<void(const doc::Snapshot& of, doc::TrackId track)> ask) { askTrack_ = std::move(ask); }
  void setTrackLowering(const doc::Snapshot& of, doc::TrackId track, std::shared_ptr<const doc::LoweredProject> lowered);

private:
  static constexpr size_t kFitEntries = 4;  // In × Out channels of a group that is fitted (stereo)
  enum class Fit : uint8_t { Untried, None, Found };
  struct Cached {  // one evaluation of a group (one grid)
    Curve curve;
    uint64_t stamp = 0, key = 0, used = 0;
    size_t points = 0;
    double rate = 0.0;  // (the rate it was evaluated at)
    Fit fit = Fit::Untried;  // VS.45: whether it is one section per channel pair, at these values
    std::array<graph::SecondOrder, kFitEntries> sections;
    std::array<uint8_t, kFitEntries> same{};  // the first channel pair with this one's section (itself: it is the first)
  };
  // VS.45: a grid's frequencies as a section reads them.
  struct FitGrid {
    uint64_t key = 0;
    double rate = 0.0, first = 0.0, last = 0.0;
    std::vector<graph::FitPoint> points;
  };
  // Grids per group: a display's grid and the delay area's shifted one, each at the knob and at the ghost positions — of two displays
  // drawn at sizes that need different ones (PL.2).
  static constexpr size_t kKeys = 8;
  struct Entry {
    doc::DeviceId group;
    std::unique_ptr<doc::GroupResponse> response;
    std::string error;            // empty: prepared
    doc::Snapshot updated;        // the snapshot its controls were read from
    doc::TrackId track;           // VS.53: the group's
    doc::Snapshot of;             // VS.53: the last snapshot known to have the structure it was prepared from (not one the compile is still behind)
    Cached cached[kKeys];
  };
  struct TransferEntry {  // DY.3
    doc::DeviceId group;
    std::unique_ptr<doc::GroupTransfer> transfer;
    std::string error;      // empty: prepared
    doc::Snapshot updated;  // the snapshot its controls were read from
    doc::TrackId track;     // VS.53: as Entry's
    doc::Snapshot of;
    struct Cached {
      TransferCurve curve;
      uint64_t stamp = 0, key = 0;
      size_t points = 0;
      double rate = 0.0;
    } cached[2];  // at the knob, at the ghost positions (bug-mod-ghost)
  };
  struct Series {
    doc::DeviceId name;
    std::vector<uint64_t> versions;  // the members' evaluations it was made from (0: passed through)
    uint64_t key = 0;
    Curve curve;
    // VS.45: the product of the members that rest while others move, so that a frame multiplies the moving ones only: which evaluations
    // are in it (0: that member is not). Independent channels only: there the order of the factors is free.
    std::vector<std::complex<double>> rest;
    std::vector<uint64_t> resting;
  };
  void sync();  // a new structural revision: drop what was prepared
  void clear();
  const doc::LoweredProject* aloneOf(doc::TrackId track);  // VS.53: a frozen track's own lowering; null: not frozen, none, or it is asked for now
  // Without an app: the document lowered here (once per structural revision); false: no lowering (lowerError_).
  bool lowerHere();
  Entry* find(doc::DeviceId g) noexcept;
  bool mayPrepare() noexcept;  // IS.9: false: put off
  struct Prepared {            // … and the time one takes
    explicit Prepared(GroupResponses& x) noexcept : r(x), t0(std::chrono::steady_clock::now()) { ++r.preparations_, ++r.portion_; }
    ~Prepared() { r.portionMs_ += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(); }
    Prepared(const Prepared&) = delete;
    Prepared& operator=(const Prepared&) = delete;
    GroupResponses& r;
    std::chrono::steady_clock::time_point t0;
  };
  // VS.45: `r`'s sections into c.sections (c.fit says whether it has them), and its curve on `hz` from them.
  void fitSections(doc::GroupResponse& r, std::span<const double> hz, double rate, Cached& c) noexcept;
  void drawSections(std::span<const double> hz, uint64_t key, double rate, Cached& c);
  // VS.45: s.curve starts as the product of the members at rest (s.rest, made anew when it has to be), or as 1.
  void multiplyRested(Series& s, std::span<const Curve* const> cs, std::span<const uint64_t> vs, size_t size);
  static constexpr uint32_t kRestAgain = 4;  // this many members at rest beside it: it is made again with them
  // bug-mod-ghost: the driven controls held at the knob or at their ghost positions (see usePositions).
  void holdDriven(doc::GroupEvaluator& e) noexcept;
  // The series cache's key of grid `key` in the current mode (a series' product is kept per mode).
  uint64_t modeKey(uint64_t key) const noexcept { return ghost_ ? key ^ 0x6A09E667F3BCC909ull : key; }

  ViewContext& ctx_;
  uint64_t revision_ = 0;
  std::shared_ptr<const doc::LoweredProject> lowered_;  // the app's (shared), or made here
  std::string lowerError_;
  bool lowerTried_ = false;
  bool waiting_ = false;  // EQ.4b: a structural revision the app's compile has not lowered yet
  std::deque<Entry> entries_;  // (references stay valid while entries are added)
  std::deque<Series> series_;
  std::deque<TransferEntry> transfers_;  // DY.3
  std::vector<uint64_t> scratchVersions_;
  std::vector<doc::DeviceId> scratchMissing_;
  std::vector<const Curve*> scratchCurves_;
  std::vector<std::complex<double>> scratchH_, scratchNext_;
  uint32_t lowerings_ = 0;
  uint64_t transferEvaluations_ = 0, evaluations_ = 0;
  const panel::PanelTarget* positions_ = nullptr;
  bool ghost_ = false, sawGhost_ = false;
  uint64_t versions_ = 0, uses_ = 0;
  Pace pace_ = Pace::All;  // IS.9
  uint32_t portion_ = 0;   // prepared since setPace, and the time it took
  double portionMs_ = 0.0, portionMax_ = kPortionMs;
  uint64_t putOffs_ = 0, preparations_ = 0;
  std::array<FitGrid, 8> fitGrids_;  // VS.45 (the displays' grids, two at each of three sizes (PL.2), and room for others: the oldest goes)
  size_t nextFitGrid_ = 0;
  uint64_t solved_ = 0;
  std::vector<uint8_t> scratchRested_;   // per member of a series
  std::vector<uint32_t> scratchPlace_;  // per member with a curve: its place in the series
  struct Alone {  // VS.53: a frozen track lowered by itself
    doc::TrackId track;
    doc::Snapshot of;     // as Entry's
    doc::Snapshot asked;  // what the app was asked with; null: it has answered
    std::shared_ptr<const doc::LoweredProject> lowered;
  };
  std::vector<Alone> alone_;
  std::function<void(const doc::Snapshot&, doc::TrackId)> askTrack_;
};

}  // namespace pq::views
