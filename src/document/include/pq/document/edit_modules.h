#pragma once

// Edit builders (BS.4: one part of the edit operations; what they are, their rules: edit_core.h).

#include <cstdint>
#include <optional>
#include <span>
#include <string_view>

#include "pq/document/edit_core.h"
#include "pq/document/module_enums.h"

namespace pq::doc::ops {

// ---- EQ.3: the EQ's bands (pq/document/modules.h "the band and the EQ"; docs/plans/EQ.md "Ops") -------------------
// Each one undo step; the EQ's band strip is laid out again in the same step (modules.h layEqStrip) when the bands change.
// Bands are found by role (modules.h eqInfo / bandInfo). Type, Stages and Mode are structural (one recompile), as a
// knob on those blocks is.
// A band (eqBandBlocks: `type` a dsp::SvfMode index 0 … 7, Q √½, one stage) into chain `chain` (0 = A, 1 = B) of EQ
// `eq`, placed in the series by frequency (before the first band above `freqHz`). Refused past kMaxBandsPerChain.
// Edit::devices: the band's group first.
EditResult addBand(const Project& p, IdSource& ids, DeviceId eq, uint32_t chain, uint32_t type, double freqHz, double gainDb);
// The band and what is inside it; its chain closes over it. Removing the soloed band restores the others.
EditResult removeBand(const Project& p, IdSource& ids, DeviceId band);
// A PAINTED band (an EQ brush made it, and its gain lane holds strokes: edit_eq_brush.h) on the EQ's panel. A knob there would switch
// the lane off (view_context.h automationOverrides), and with it every stroke of the band in the song. So its Frequency, Q, Gain and
// Threshold stand for ALL of its strokes instead: each shows what the strokes do at the playhead, and turned, its whole lane turns with
// it, measured where the band does the most. The strokes keep their shape and their places in the song.
// That position of value block `block`; none: a knob like any other (no lane on it, or no strokes in its band).
std::optional<double> strokesPosition(const Project& p, DeviceId block);
// `block`'s lane turned until strokesPosition is `position`: Frequency and Q by a factor, Gain by a factor of its dB (through 0 dB a cut
// becomes a boost, but at 0 dB there would be no strokes left: it stops kStrokesLeastDb before), Threshold by a number of dB, each as far as
// all of the lane stays in the control's range. Only its points change: no compile. For a drag `p` is the document it began on.
inline constexpr double kStrokesLeastDb = 0.5;
EditResult turnStrokes(const Project& p, DeviceId block, double position);
inline constexpr std::string_view kStrokesTurned = "Painted band: all of its strokes change together. To change one of them, use the EQ Brush in the Visualizer.";
// What a preset of `devices` holds: copyBlocks of them without the bands an EQ brush made (edit_eq_brush.h). Those are strokes at
// places in this song, they would play nothing anywhere else. `strokes`: there were some (kNoStrokesInPreset says it to the user).
struct PresetBlocks {
  BlockSet blocks;
  bool strokes = false;
};
inline constexpr std::string_view kNoStrokesInPreset = "Painted strokes are not part of a preset.";
Result<PresetBlocks> presetBlocks(const Project& p, std::span<const DeviceId> devices);
EditResult setBandType(const Project& p, DeviceId band, uint32_t type);
EditResult setBandStages(const Project& p, DeviceId band, uint32_t stages);  // 1 … 64; a dynamic band: 1 (else kBandOneStage)
// Mode (doc::EqMode). The first switch to L/R or M/S while chain B is empty copies chain A into it (fresh ids).
EditResult setEqMode(const Project& p, IdSource& ids, DeviceId eq, EqMode mode);
// The band group switched off (passes its input through) or on. While another band of its chain is soloed it only
// changes what unsoloing restores.
EditResult setBandBypass(const Project& p, DeviceId band, bool bypass);
// Solo: every other band of the chain switched off, each remembering its state (kSoloRestoreSetting), the band on and
// marked (kBandSoloSetting); soloing another band unsolos the first. Unsolo restores them. Settings: undo and save keep it.
EditResult setBandSolo(const Project& p, DeviceId band, bool solo);
// VS.11 (modules_eq.h "DYNAMIC BAND"): the band answers to the sound, or is static again. The first time it gets the blocks for it
// (Edit::devices), later only its Dynamic block turns: Threshold and the others, their lanes and the sidechain stay. The EQ (a
// band alone: the band) declares how it reads its input while a band is dynamic (lanes.h kStereoInputSetting), the panel shows
// the controls only then, and Stages go to 1 (modules_eq.h kBandOneStage; static again they stay there, free to go up). `thresholdDb`: also sets Threshold. A structural edit, one undo step; nothing to change: empty.
// Refused: a type without a gain switched on, a band whose circuit was rebuilt so that its output is no single filter.
EditResult setBandDynamic(const Project& p, IdSource& ids, DeviceId band, bool on, std::optional<double> thresholdDb = {});

// ---- MX.6 / MX.9: the Math module (pq/document/modules.h "the Math module"; math_expr.h; docs/plans/MX.md) ----------
// The equation of Math group `math` set to `text` (parseMathExpr; a text that does not parse is refused with the
// parser's message and offset, nothing changed): the equation's blocks (its direct atoms, unroled value blocks and —
// MX.9 — child groups with all inside them) removed, every cable into its Out with them, and mathEquationBlocks placed
// (a leaf's atoms; else one child Math module per operation, hand-placed positions not kept); a letter the new equation
// adds gets its side (child group, value 0, normal), a letter it no longer uses
// loses its side and every cable into it — BR17.F: unless exactly one letter went and one came, a RENAME: the side stays
// under the new letter with its value and cables; the chain input (modules.h mathChainLetter) keeps the In wire on its
// side, the cables following their letters —; surviving letters keep child group, value block and cables (ids unchanged),
// Tolerance and the wires from the group's Out stay; the Tolerance jack comes with == / != and goes without (MX.9:
// inside a Math module it is cabled from the enclosing one's, made there too where missing, up through every Math
// module around); the panel is rebuilt (mathPanel: the canonical text on its equation element; the compact face
// directly inside a Math module, the full one elsewhere — MX.10) — one undo step, a structural change (one recompile;
// the engine hot-swaps click-free). Edit::devices: the new blocks directly in `math`. The same text again rebuilds it (a
// hand-edited circuit restored; also a module in the no-equation state, MX.10). Typed into a module INSIDE a Math
// module, the texts of the modules around follow in the same step (apply.cpp finishMath). Refused where the children
// would nest past kMaxGroupDepth. MX.10: delays (X[-n], z^-n) become delay modules, y a cable back (modules.h).
EditResult setMathEquation(const Project& p, IdSource& ids, DeviceId math, std::string_view text);
// BR17.F (modules.h "ORDER"): the letters of Math module `math` in the order `letters` (a permutation of its letters):
// their places set, the first port (the group's In) moved to the new first letter with the cables following their
// letters, the face's rows and ports rebuilt in that order — one undo step. The same order: an empty edit.
EditResult setMathOrder(const Project& p, IdSource& ids, DeviceId math, std::span<const uint32_t> letters);
// MX.24 (modules.h MathFace): a single operation's FULL face on or off — the group's `mathOpen` and, while the text is one
// operation, its blocks built again: opened, the operation is ONE CHILD Math module inside (round; the circuit area draws
// it — a leaf's atom blocks are not drawn inside an area, only modules' faces are), closed, its atoms again. One undo
// step (a structural change only when the inside is rebuilt).
EditResult setMathOpen(const Project& p, IdSource& ids, DeviceId math, bool open);

// MX.17 (docs/plans/MX.md "MX.17"; bug 2026-12-08_20-57-19): programming inside a Math module by cables — a NEW INPUT
// of Math module `math`, cabled into input (`to`, `param`) of a block inside it (an inner module's jack). The letter is
// mathFreeLetter: the first of A, B, C, D, F … Z (never E: the constant; BR17.F: Y, Z first in a module with X; the new
// input goes last in the letters' order) that is no input of the module yet and no
// single-letter name of a module inside it (a line's variable). The edit adds that letter's side (its jack and typed
// value, 0; letter A also the module's chain input) and the cable; the module's text and face follow in the same undo
// step (finishMath: the letter appears in the line that reads it; a row on the face). `letter` (optional): the letter
// taken. Refused: not a Math module, `to` not inside it, no letter free. An input that later ends up read by nothing
// stays an input (its jack and row stay) until the module's text is typed again — setMathEquation drops the sides of
// letters the text does not read, as it always did.
std::optional<uint32_t> mathFreeLetter(const Project& p, DeviceId math);
EditResult addMathInput(const Project& p, IdSource& ids, DeviceId math, DeviceId to, std::string_view param, uint32_t* letter = nullptr);

// ---- MB.1: the Multiband Split's band count (pq/document/modules.h "the Multiband Split") ---------------------------
// `group` (multibandInfo) gets `bands` (2 … 5) bands in one undo step, destroying no work (QUESTIONS Q?-MB.1-a): each
// band added splits the widest band (octaves; the outer bands bounded at 20 Hz / 20 kHz) at its log-centre (≥ 1/6
// octave from its edges), the split band keeping its group as the lower half and a fresh group the upper; each band
// removed is the TOP one (its group and cables go with the highest crossover; the band below reaches 20 kHz). Every
// other band keeps its group (cables, Gain / Mute / Solo, automation) and every other crossover its value; the kept
// blocks get their new positions' roles and names (Low … High, Crossover n); the wiring inside is built again
// (multibandInside); Slope stays; the panel is rebuilt. The same count: an empty edit.
EditResult setMultibandBands(const Project& p, IdSource& ids, DeviceId group, uint32_t bands);
// MC.1: band `band` (0 = the lowest) goes with its group and cables; the one below it takes its range (for the lowest band, the
// one above it), so one crossover goes too. Every other band and crossover keeps what it has. Refused with two bands left.
EditResult removeMultibandBand(const Project& p, IdSource& ids, DeviceId group, uint32_t band);

}  // namespace pq::doc::ops
