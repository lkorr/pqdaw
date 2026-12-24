#pragma once

// GR.1 / GM.1: a groove — the document form of a repeating rhythm warp (docs/plans/GR.md "Model", docs/plans/DR.md
// "GM · the groove as generator + offsets"). A groove stores what its controls say plus the hand offsets; its NODES
// are derived by the one function grooveNodes. Node k says "written position src_k plays at dst_k"; the map is
// piecewise linear between the nodes (proportional, not anchored to the nearest node) and repeats every period.
// (0, 0) and (period, period) are pinned and implied, so the map is continuous across cycles and identity at
// whole-cycle edges.
//
// The controls ("EDO : MOS = subdivisions : MOS groove"):
//   divisions n   the period cut in n equal written steps: src_k = round(k · period / n), k = 1 … n − 1. It is also
//                 the grid of the track the groove sits on (views: the piano roll's grid inside the section).
//   mos           optional: nL large and nS small steps, nL + nS == n, arranged as the maximally even word (the same
//                 word the arp's Euclid uses: pq::euclidOnset(j + r, nL, n) for some step offset r) in MODE `rotation`
//                 (GL.2): the word's distinct rotations ordered brightest → darkest (L steps earliest first; the
//                 tuning MOS circle's order of a scale's modes), so rotation + 1 is the next mode down the generator
//                 chain — 3L 5s: LsLssLss, LssLsLss, LssLssLs, sLsLssLs, … (grooveModeOffset). nL == 0: plain
//                 division.
//   hardness h    ∈ [−1, 1] = (L − s) / (L + s), so L : s = (1 + h) : (1 − h). 0: equal steps (the division itself);
//                 1/3: 2:1; +1: the s steps vanish (nL equal steps); −1: the L steps vanish (nS equal steps). aLbs at
//                 h < 0 is the pattern of bLas at −h: one control crosses 3L5s → 8 equal → 5L3s. Generated dst of
//                 division k: period · (cL·(1 + h) + cS·(1 − h)) / (nL·(1 + h) + nS·(1 − h)), cL / cS = the L / s
//                 steps before k. At L : s = p : q the nodes sit on the period / (nL·p + nS·q) grid, exactly when
//                 that divides the period.
//   swing s       ∈ [−1, 1]: every second node (k odd: the off-beats) moves s of the way from where the generator
//                 put it toward its next even neighbour (s < 0: toward the previous one), in played time:
//                 dst = D_prev + f' · (D_next − D_prev), f = (D − D_prev) / (D_next − D_prev), f' = f + s · (1 − f)
//                 (s ≥ 0) or f + s · f. On straight 8ths s = 1/3 puts the off-beat on the triplet (2/3 of the pair).
//                 Swing alone is 1L1s per pair with hardness s: one formula.
//                 USER-FACING NUMBER: the arpeggiator's Groove convention (pq/engine/arp.h: odd steps g · L / 2
//                 late): percent = 200 · s (grooveSwingPercent), so 100 % = the off-beat half a step late (the dotted
//                 3:1 feel), 66.7 % = the triplet, exactly what the same number does on the arp. The controls offer
//                 ± 100 % (s ∈ [−0.5, 0.5]); the model accepts the whole [−1, 1].
//   offsets       n − 1 hand deltas in ticks added to the generated dst (a node drag writes dragged dst − generated
//                 dst); empty = none. Hardness / swing / rotation changes keep them, a new division count or MOS
//                 clears them.
// Where one starts (GU3.1): on a MOS half large, half small at 1:1 (grooveStart): equal steps, one drag of the hardness
// from being uneven. The plain division is a pick.
//   amount        [0, 1] blend toward identity, applied at compile only.
// grooveNodes = divide → MOS → swing → + offsets → normalise (dst strictly increasing, every step ≥ 1 tick: this is
// also what clamps the hardness ends). The RT form, its compile step and every warped lookup are pq/core/time_warp.h
// (addGrooveCycle below is the one entry; no warp math is duplicated here). Not RT code.

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "pq/core/time.h"
#include "pq/core/time_warp.h"

namespace pq::doc {

inline constexpr Ticks kMaxGroovePeriod = kMaxWarpPeriod;
inline constexpr int32_t kMaxFigure = 64;                    // GrooveFigure's capacity
inline constexpr int32_t kMaxGrooveDivisions = kMaxFigure;   // every groove fits a figure

struct GrooveNode {  // 0 < src < period, strictly increasing in both src and dst
  Ticks src = 0;
  Ticks dst = 0;
  friend bool operator==(const GrooveNode&, const GrooveNode&) = default;
};

struct GrooveMos {  // nL + nS == divisions; nL == 0 (then nS == 0, rotation == 0): plain division
  int32_t nL = 0, nS = 0, rotation = 0;  // rotation: the mode, in [0, grooveModeCount)
  bool on() const noexcept { return nL > 0; }
  friend bool operator==(const GrooveMos&, const GrooveMos&) = default;
};

struct Groove {
  Ticks period = 0;            // 0 = no groove
  int32_t divisions = 1;       // n ∈ [1, min(period, kMaxGrooveDivisions)]
  GrooveMos mos;
  float hardness = 0.0f;       // [−1, 1]; 0 without a MOS
  float swing = 0.0f;          // [−1, 1]
  std::vector<Ticks> offsets;  // empty, or n − 1 deltas (not all 0), each in [−period, period]
  float amount = 1.0f;         // [0, 1]
  friend bool operator==(const Groove&, const Groove&) = default;
};

// ---- The derivation -------------------------------------------------------------------------------------------------
// The nodes of `g` (the top of this file): n − 1 of them, normalised (what pq::normalizeWarpNodes keeps as is). `g`
// need not be normal (it is normalised first). The second form reuses `out`'s storage (no allocation once it has held
// a groove of that size: the views derive per paint).
std::vector<GrooveNode> grooveNodes(const Groove& g);
void grooveNodes(const Groove& g, std::vector<GrooveNode>& out);
// The same without the hand offsets (what a node drag measures its offset from).
std::vector<GrooveNode> grooveGeneratedNodes(const Groove& g);
// Whether the groove changes nothing (every dst == src): no MOS warp, no swing, no offsets in effect.
bool grooveIsStraight(const Groove& g);

// ---- The figure (what the Drum Sequencer reads) ---------------------------------------------------------------------
// Step k of n: written start src[k], played start dst[k] (step 0 at 0 / 0; the groove's amount is NOT applied: dst
// is the full groove), cls[k] = the step's length class AS IT SOUNDS: 0 for a long step or the only class, 1 for a
// short one. The classes come from the generator (DR.6), not from the MOS key:
//   a MOS with hardness h ≠ 0   the MOS word; h > 0: its L steps are the long ones (class 0), h < 0: its L steps are
//                               the SHORT ones (class 1) — 3L 5s left of centre is classed as the 5L 3s it plays,
//                               and 4L 4s left of centre swaps too;
//   else swing ≠ 0              pairs: swing > 0 the first step of each pair is long, the second short (swing < 0
//                               the other way round), so swung 8ths are the same figure as 4L 4s at that ratio; an
//                               odd last step has no partner: class 0;
//   else (plain division, or a MOS at h = 0: equal steps)   one class.
// Hand offsets move dst but do not re-class a step. Entries past n are 0.
struct GrooveFigure {
  int32_t n = 0;
  Ticks period = 0;
  int32_t beats = 0, sub = 1;  // GL.6: the steps as beats × sub-beats (one groove: n × 1; grooveLayersFigure: the meter)
  std::array<Ticks, kMaxFigure> src{}, dst{};
  std::array<uint8_t, kMaxFigure> cls{};
};
// The figure of `g`; without a groove (period < 2) the straight default: 16ths of `bar` (ticks of one bar; fewer
// steps when the bar is shorter than 16 ticks).
GrooveFigure grooveFigure(const Groove& g, Ticks bar);

// ---- MOS list ---------------------------------------------------------------------------------------------------------
// GC.1: one entry per FAMILY — the unordered pair {a, b}, a + b = n, both ≥ 1, stored a ≤ b, a ascending (non-coprime
// ones too: 4L4s is swing). aLbs and bLas are one family: the hardness is bipolar, its left half plays the mirror (DR.4),
// so the list does not offer both. Empty for n < 2. (A stored MOS with nL > nS stays a valid document: grooveSetMos and
// normalizeGroove accept either orientation.)
std::vector<GrooveMos> grooveMosList(int32_t n);
std::string grooveMosLabel(GrooveMos m);     // "3L 5s"; "—" when off
// DR.4: the family that SOUNDS — `g.mos` with its counts swapped when the hardness is left of centre (h < 0: the
// stored "s" steps are the long ones, so 3L 5s plays as 5L 3s; the rotation is the stored one). The stored key
// (g.mos: what the MOS list selects) is unchanged; readouts of the rhythm (the grid chip, the hardness status) show this.
GrooveMos grooveSoundingMos(const Groove& g) noexcept;
// GC.1: whether the family of `g` sounds with more L than s steps (its sounding nL > nS; for nL == nS: a hardness left
// of centre); false without a MOS. The MOS list reads mirrored then ("5L 3s" for the pair {3, 5}), and a pick keeps
// that side (grooveSetMosPair).
bool grooveMosMirrored(const Groove& g) noexcept;
// The orientation the list shows pair {a, b} in for `g` (what a pick of it sounds as): {b, a} when grooveMosMirrored
// and a ≠ b, else {a, b}. For g's own family this is grooveSoundingMos(g) (rotation aside).
GrooveMos grooveMosPairShown(const Groove& g, GrooveMos pair) noexcept;
// Whether `pair` is g's family, in either orientation.
bool grooveIsMosFamily(const Groove& g, GrooveMos pair) noexcept;
// L : s of a hardness as the simplest ratio within reach ("2:1", "1:1", "3:5"; "1:0" / "0:1" at the ends), else two
// decimals ("1.37:1").
std::string grooveHardnessLabel(float h);
constexpr float grooveHardnessOfRatio(int32_t L, int32_t s) noexcept {  // (L − s) / (L + s)
  return L + s > 0 ? static_cast<float>(L - s) / static_cast<float>(L + s) : 0.0f;
}
// The user-facing swing number (the arp's Groove convention, the top of this file) ↔ the stored s.
constexpr double grooveSwingPercent(double s) noexcept { return 200.0 * s; }
constexpr double grooveSwingOfPercent(double percent) noexcept { return percent / 200.0; }

// ---- Setters (editor actions; each returns a normal groove) ---------------------------------------------------------
// n equal divisions of the period, straight; n clamped to [1, min(period, kMaxGrooveDivisions)]; amount 1.
Groove grooveDivide(Ticks period, int64_t n);
// GU3.1: the MOS a groove of n steps starts on: ⌈n / 2⌉ large and ⌊n / 2⌋ small in the first mode (7: 4L 3s; 8: 4L 4s,
// swing). Off for n < 2.
constexpr GrooveMos grooveStartMos(int32_t n) noexcept { return n >= 2 ? GrooveMos{(n + 1) / 2, n / 2, 0} : GrooveMos{}; }
// GU3.1: a new groove: grooveDivide on grooveStartMos at hardness 0 (1:1): the same nodes, table and sound.
Groove grooveStart(Ticks period, int64_t n);
// The same controls over another period: hand offsets scaled with it (rounded); divisions clamped to the new period.
Groove grooveSetPeriod(const Groove& g, Ticks period);
// A new division count: on grooveStartMos of it, the hand offsets gone (hardness, swing and amount stay; a plain division
// comes to 1:1).
Groove grooveSetDivisions(const Groove& g, int64_t n);
// The MOS nL L + nS s (nL + nS must be g.divisions, both ≥ 1; anything else: no MOS). The hand offsets go when the
// key changes; the rotation (mode) is kept (mod the new mode count); a hardness of 0 becomes 1/3 (2:1) so the pick is
// audible.
Groove grooveSetMos(const Groove& g, int32_t nL, int32_t nS);
// GC.1: a pick from the family list: `g` unchanged when {a, b} is already its family (either orientation); else the
// pair stored a ≤ b through grooveSetMos, its hardness on the side that sounds as the list showed it (negative when
// grooveMosMirrored(g) and a ≠ b, else positive; magnitude kept, 0 → 2:1). Not a pair of g.divisions: no MOS.
Groove grooveSetMosPair(const Groove& g, int32_t a, int32_t b);
Groove grooveSetHardness(const Groove& g, double h);  // offsets kept; no effect without a MOS
Groove grooveSetRotation(const Groove& g, int32_t rotation);  // offsets kept; any integer (mod the mode count)
// ---- Modes (GL.2) ----
// How many distinct modes the MOS has: n / gcd(nL, n) (4L 4s: 2); 1 without a MOS.
int32_t grooveModeCount(GrooveMos m) noexcept;
// The step offset r of mode `mode` (taken mod the count): its step j is L when pq::euclidOnset(j + r, nL, n).
int32_t grooveModeOffset(GrooveMos m, int32_t mode) noexcept;
// The word of `g` as it SOUNDS ("LsLssLss"; L = a long step: a MOS left of centre swaps the letters, as
// grooveFigure classes them); empty without a MOS.
std::string grooveWord(const Groove& g);
Groove grooveSwing(const Groove& g, double s);        // sets the swing; offsets kept
// A node drag: node k (0-based index into grooveNodes) plays at `dst` (clamped between its neighbours, ≥ 1 tick each
// side): offsets[k] = dst − generated dst.
Groove grooveSetNode(const Groove& g, std::size_t k, Ticks dst);
// The hand offsets cleared (division, MOS, hardness, swing kept).
Groove grooveReset(const Groove& g);

// ---- Validation ---------------------------------------------------------------------------------------------------
// period clamped to [0, kMaxGroovePeriod] (< 2: divisions 1, nothing else), divisions to [1, min(period,
// kMaxGrooveDivisions)], a MOS that does not add up to the divisions dropped (rotation reduced mod the mode count), hardness and
// swing to [−1, 1] (NaN → 0; hardness 0 without a MOS), amount to [0, 1] (NaN → 1), offsets dropped unless there are
// n − 1 of them and one is not 0, each clamped to [−period, period].
Groove normalizeGroove(Groove g);
bool grooveIsNormal(const Groove& g);  // normalizeGroove(g) == g

// FNV-1a over every field of the normal form (equal grooves hash equal): a cheap key for caches of derived nodes.
uint64_t grooveHash(const Groove& g) noexcept;

// The doc → RT compile: one cycle table of `g` in `pool` (amount applied there), kIdentityCycle when it is the
// identity. Place it with WarpPool::addWarp({cycle, begin, end, origin}).
WarpCycleId addGrooveCycle(WarpPool& pool, const Groove& g);

// ---- Layers (GL.1, docs/plans/BR13.md "GL.1"; NESTED since GL.6, docs/plans/BR14.md D1) --------------------------------
// A track's groove section has TWO layers, each a whole groove above (its own divisions, MOS, hardness, rotation,
// swing, offsets, amount): the BAR layer (the views offer a span of 1, 2 or 4 bars) and the BEAT layer. A layer with
// period < 2 is off. The layers NEST — the groove is the section's metric grid (the Hindustani split between the
// cycle's beat count and the jati of each beat):
//   the bar layer's N divisions are the section's BEATS (N = 7 over a bar of 4/4: a song in 7; the bar keeps its length
//   from the time signature: the groove divides it, it changes neither the tempo nor the meter);
//   the beat layer's n divisions cut EACH of those beats into n sub-beats (bar ÷4 · beat ÷7 in 4/4: septuplets, mishra
//   jati). While the bar layer is on, the beat layer's period is the bar's period / N (normalizeGrooveLayers keeps it
//   so, its hand offsets scaled with it); when N does not divide the bar evenly, each beat cell (its written edges at
//   tupletPosition(0, P, N, k)) holds the beat groove scaled to that cell. With the bar layer off the beat layer stands
//   alone over its own period (one beat of the signature: the views' default).
// Played time = Bar(Beat(u)): the beat layer acts on written time inside each written beat cell (swing, microtiming),
// the bar layer shapes the bar on top. The bar's division points are fixed points of the beat layer, so on the beats
// Both and Bar alone agree (a kick that follows the bar layer and a hat that follows both land together on the beats:
// Q?-GL.1-a). A straight layer moves nothing but still DEFINES the grid (grooveMeter). A layer that changes nothing
// costs nothing: the compile skips it (one layer warped = one cycle table; both = one composed table, so a lookup
// costs what a single groove's does). ÷N in a bar that N divides gives exactly the GL.1 tables (the beat layer's own
// periodic cycle), so ÷4 in 4/4 plays as it always has.
struct GrooveLayers {
  Groove bar;
  Groove beat;
  friend bool operator==(const GrooveLayers&, const GrooveLayers&) = default;
};
enum class GrooveLayer : uint8_t { Bar, Beat };
using GrooveFollow = pq::WarpFollow;
inline Groove& grooveLayer(GrooveLayers& l, GrooveLayer w) noexcept { return w == GrooveLayer::Bar ? l.bar : l.beat; }
inline const Groove& grooveLayer(const GrooveLayers& l, GrooveLayer w) noexcept {
  return w == GrooveLayer::Bar ? l.bar : l.beat;
}
// The section's period: the bar layer's when it is on (the beat layer nests inside it), else the beat layer's (0:
// none). A section's range is a whole number of them.
Ticks grooveLayersPeriod(const GrooveLayers& l) noexcept;
// The beat layer's period in `l`: bar on → round(bar.period / bar.divisions) (the nominal cell: the cells of a bar N
// does not divide differ by a tick); bar off → `standalone` (what the views give a lone beat layer: a beat of the
// signature).
Ticks grooveBeatPeriod(const GrooveLayers& l, Ticks standalone) noexcept;
// Each layer normalised; with the bar layer on, the beat layer's period set to grooveBeatPeriod (grooveSetPeriod).
GrooveLayers normalizeGrooveLayers(GrooveLayers l);
bool grooveLayersIsNormal(const GrooveLayers& l);
// Whether neither layer changes anything (an off layer is straight).
bool grooveLayersIsStraight(const GrooveLayers& l);
uint64_t grooveLayersHash(const GrooveLayers& l) noexcept;

// GL.6: THE metric grid of a section — one cycle of `period` ticks holding `beats` beats (the bar layer's N: equal
// written cells, tupletPosition(0, period, beats, k)), each cut in `sub` equal sub-beats (the beat layer's n). Bar on:
// {bar.period, N, beat on ? n : 1}; bar off, beat on: {beat.period, 1, n}; neither: {0, 0, 1}. The roll's and the
// arrangement's grid inside the section (views: trackGridSections → pq::GridSection) and the Drum Sequencer's steps
// (grooveLayersFigure) are this grid, straight layers included.
struct GrooveMeter {
  Ticks period = 0;
  int32_t beats = 0;
  int32_t sub = 1;
  friend bool operator==(const GrooveMeter&, const GrooveMeter&) = default;
};
GrooveMeter grooveMeter(const GrooveLayers& l) noexcept;
// The section's step figure (what the Drum Sequencer reads): beats · sub steps (n = 0 when that passes kMaxFigure),
// step (k, j) written at tupletPosition(c_k, len_k, sub, j) inside beat cell k = [c_k, c_k + len_k); dst through the
// composed map (amounts applied); length classes from the finer layer that has two (the beat layer's step j, else the
// bar layer's beat k: every sub-beat of a long beat is long). `beats` / `sub` of the result are the meter's.
GrooveFigure grooveLayersFigure(const GrooveLayers& l);
// "7 × 3 · 2+2+3": the meter's beats × sub-beats (" × n" only when n > 1) and the beats' conventional grouping
// (pq/core/meter_grouping.h, only when it is not all twos); empty without a meter.
std::string grooveMeterLabel(const GrooveMeter& m);

// The map `follow` names as one cycle (amounts applied): its period (0: identity) and interior nodes (normalised as
// pq::normalizeWarpNodes keeps them). Beat = the nested beat layer alone (over the bar's period when the bar layer is
// on), Bar = the bar layer alone, Both = Bar(Beat(u)) with nodes at every knot of the composition (computed with the
// exact integer maps of each compiled cycle). The display (the arrangement overlay) and addGrooveCycle below use it.
void grooveComposed(const GrooveLayers& l, GrooveFollow follow, Ticks& period, std::vector<WarpNode>& nodes);
// The doc → RT compile of what `follow` names: kIdentityCycle when it is the identity; one warped layer compiles
// exactly as addGrooveCycle(pool, that layer).
WarpCycleId addGrooveCycle(WarpPool& pool, const GrooveLayers& l, GrooveFollow follow = GrooveFollow::Both);

}  // namespace pq::doc
