#pragma once

// Built-in modules (BS.4: one part of them; what a module is, the catalogue: modules.h).


#include "pq/document/modules.h"

namespace pq::doc {

// ---- DY.4: the Compressor (docs/plans/DY.md "DY.4"; SPEC §8 Compressor, sidechain) -------------------------------------
// A group of atom and value blocks (no native engine), stereo, everything block-wise (the only recursion is inside the
// `follow` kernel):
//   detector  det = mux(Sidechain, In, lerp(In, SC, SC Mix)) — SC is the child group "Sidechain" (its In is where a cable
//             from another track lands: a compensated sidechain, lower.h "Sidechains"; inside: an EQ Band child group
//             (High Pass 100 Hz) chosen by "EQ On" (off), then a smoothed Gain); Sidechain is set to 1 by the cablesource
//             picker when a source is picked (0 at None)
//   level     Detector 0 Peak: max(|L|, |R|) (linked); 1 RMS: sqrt(window(max(L², R²), 5 ms, mean)) (Q261: the
//             detector and the law are two switches, so RMS expansion works)
//   envelope  Env Log (default): dB = fast_gain_to_db(max(level, 1e-6)) → Gain Computer → follow(GR, Attack, Release);
//             Env Lin: follow(level, Attack, Release) → dB → Gain Computer. Auto release (Auto 1): the follower is
//             max(follow(·, a, rel / 4), follow(·, a, rel · 4) − 3 dB) — on GR (Log: minus 3 dB of reduction) or on the
//             level (Lin: × 10^(−3/20)): a short transient recovers at rel / 4, a long stretch of compression lets go of
//             its last 3 dB at rel · 4
//   computer  the child group "Gain Computer" (memoryless: In = level dB, Out = reduction dB ≥ 0; its own value blocks
//             Threshold, Ratio, Knee): s = over = x − T (Law 0 Compress) or under = T − x (Law 1 Expand), k = clip(s + W/2, 0, W),
//             body = k² / (2·max(W, 1e-3)) + max(0, s − W/2); Compress GR = (1 − 1/R)·body; Expand (downward, slope R
//             below T) GR = min((R − 1)·body, 70 dB). The `transfer` element draws it (units db, output reduction)
//   output    GR = max(env, 0) (the block "GR": the meter's and the jack's signal, a cable source like any output);
//             g = fast_db_to_gain(Makeup − GR); out = latency(In, 0, Lookahead) · gain_add(1, g − 1, Dry/Wet) (the dry /
//             wet a smoothed mono gain on the delayed input: dry + w·(wet − dry) with wet = dry·g, one stereo multiply);
//             Listen 1: Out = det (what the detector hears)
// Stepped switches (Detector, Law, Envelope, Auto, Sidechain, EQ On, Listen) lower as literals (lower.h "Structural value
// blocks"): a change recompiles and only the chosen path is computed. Lookahead (0 / 1 / 10 ms: a stepped curve in
// seconds, its positions 0, ½, 1) feeds latency's const `time` (constFeeds): the delay and the reported latency are
// round(la · sr) samples (PDC follows; a change recompiles). Value blocks are found by name (Device::name).
// Panel: the transfer display, the GR (reduction) and Out (level, on the module's output) meters with their labels
// and dB scales (AU.dsp, RB-DY L13), the GR jack; knobs Threshold, Ratio, Attack, Release, Knee, Makeup, Dry/Wet; Auto
// under Release; chips Envelope (under Knee), Lookahead, Detector, Law; the Sidechain section (cablesource, Gain, Mix,
// EQ On + Frequency, Listen).
// Sleep (AU.dsp, RB-DY H4; pq/graph/schedule.h "Sleep plan"): on a silent input the Gain Computer's input is the
// −120 dB floor, its reduction a constant (whatever the controls), so the followers converge on it (or decay, Lin) and
// the region sleeps once they rest; the reduction releases to 2^-30 dB first (≈ 24
// release time constants, Auto: of rel · 4: QUESTIONS Q?-AU.dsp-a).
inline constexpr double kCompressorRmsSeconds = 0.005;
inline constexpr double kCompressorExpandCapDb = 70.0;
inline constexpr double kCompressorAutoOffsetDb = 3.0;
BlockSet compressorBlocks(IdSource& ids, const StockModuleOptions& o = {});

// ---- DY.6: the Limiter (docs/plans/DY.md "DY.6"; SPEC §8 Limiter) -------------------------------------------------------
// A group of atom and value blocks (no native engine), stereo, block-wise like the Compressor. With la the Lookahead
// (1.5 / 3 / 6 ms: a stepped curve in seconds, positions 0 / ½ / 1, feeding the const `time` of the windows and the
// delay: constFeeds) and L = round(la · sr):
//   src     In · Gain (a smoothed gain; Gain −12 … +24 dB). Link: Stereo (one gain for both) or L-R (a gain per
//           channel); M-S was removed (Q266, user 2026-11-13: it hard-clipped up to 6 dB)
//   det     True Peak off: latency(|src|, 7) — Stereo linked as max(|L|, |R|), else per channel; True Peak on:
//           latency(truepeak(src), 1) (linked the same way). Both are 7 frames behind src (truepeak's fixed group delay
//           6, plus 1), so toggling True Peak never changes the audio's delay or the reported latency
//   r       max(0, fast_gain_to_db(det) − Ceiling) (dB over the ceiling; fast_ errors ≤ ~1e-6 relative)
//   h       window(r, la, max); g = follow(h, 0, Release) (instant attack; Auto: the Compressor's law, max(follow(h, 0,
//           rel / 4), follow(h, 0, rel · 4) − 3 dB)); b = window(g, la, mean) — the reduction (dB ≥ 0: the meter's)
//   out     latency(src, 6, la) · fast_db_to_gain(−b), then clip(·, −c, c), c = 10^(Ceiling / 20)
// Why the gain alone keeps a sample under the ceiling (Link Stereo / L-R): the output at frame n is src[n − 6 − L], whose
// det is r[m], m = n − L + 1 (det is 7 frames behind src). h[k] (k = n − L + 1 … n) is a max over r[k − L + 1 … k],
// which holds r[m] for every such k, and the follower's instant attack keeps g[k] ≥ h[k] ≥ r[m]: b[n], the mean of
// those L values, is ≥ r[m], so |out| ≤ |src|·10^(−r[m]/20) ≤ c. The final clip only trims float rounding (≈ 1e-6).
// An inf sample is ignored by the detector (window / follow read it as 0: AU.dsp, RB-DY M4) and clipped at c in the
// audio; a huge finite one (1e30: ~600 dB) is a signal like any other and releases by the release law.
// True Peak: r[m] also covers the interpolants between src[n − 6 − L] and the next sample, so the reconstructed output
// stays within the estimator's error (≤ 0.2 dB) of the ceiling.
// Reported latency = L + 6 in both True Peak modes. Every switch (Auto, Link, True Peak) is a stepped value block reaching
// muxes: literals, only the chosen path is scheduled (the default: one window pair, two followers (Auto), no truepeak,
// one linking max). Panel: knobs Gain, Ceiling, Release; Auto; chips Lookahead, Link (Stereo | L-R), True Peak; the
// reduction meter (on b) and the output level meter (on the clip), labelled, with dB scales (AU.dsp, RB-DY L13).
// Sleep (AU.dsp, RB-DY H4): fast_gain_to_db of a silent detector is −inf, so r is exactly 0 for any finite Ceiling
// and its windows and followers decay; the region sleeps once the reduction has released to 2^-30 dB.
inline constexpr double kLimiterDetectorDelay = 7.0;  // frames det runs behind src (truepeak's 6 + 1)
BlockSet limiterBlocks(IdSource& ids, const StockModuleOptions& o = {});

// ---- EF.1: the Envelope Follower (sidechain ducking by cable; user 2026-12-06) -----------------------------------------
// A group of atom and value blocks (no native engine), stereo, block-wise like the Compressor, whose pieces it shares
// (modules.cpp sidechainSection, linkedLevel): the level of a signal as a MODULATION SOURCE. MX.5 (user 2026-12-06: "it
// literally should just be creating a value from 0 to 1 ... the signal im trying to duck should just be multiplied by
// the envelope"): what reaches it is ONLY the detector's signal, and its OUTPUT IS Env — no audio passes through.
//   detector  det = mux(Sidechain, In, lerp(In, SC, SC Mix)): the Compressor's Sidechain section without Listen (the
//             child group "Sidechain" with its EQ Band and Gain, the cablesource picker, Mix)
//   level     Detector 0 Peak: max(|L|, |R|) (linked); 1 RMS: sqrt(window(max(L², R²), 5 ms, mean)); times Gain
//             (−24 … +24 dB, the block's linear gain: one mono multiply)
//   envelope  follow(level, Attack, Release) (the Compressor's ranges; defaults 5 ms / 150 ms)
//   Env       the block "Env" = clip(e, 0, 1) with e the envelope (Scale 0 Lin) or 1 + dB(max(envelope, 1e-3)) / 60
//             (Scale 1 dB: −60 … 0 dB over 0 … 1), declared 0 … 1 by its clip (wire_depth.h: a unipolar Depth source)
//   output    Out = lead(Env, Lookahead) (0 / 1 / 5 / 10 / 20 ms: a stepped curve in seconds at the positions 0, ¼, ½, ¾,
//             1 feeding lead's const `time`; a change recompiles): Env as it is, REPORTING the Lookahead as latency
//             (pq/graph atoms "lead"). Every cable that meets it at a top-level block — the audio into Math In A beside
//             Env into In B, the audio into a VCA whose gain Env modulates — is delayed by that much (lower.h "Aligned
//             cables"), and the track's output reports it (PDC delays the other tracks), so Env LEADS what it ducks by
//             the Lookahead (tests/app/test_envelope_follower_module.cpp).
// Its Env element (a modsource: drag onto a knob for a Depth cable) and its Out jack (a plain cable into any input: Math
// In B, an Oscilloscope) both give the output. Stepped switches (Detector, Scale, Sidechain, EQ On) lower as literals:
// only the chosen path is computed, and with nothing reading the output (no cable, no display) nothing is scheduled.
// Panel: the scope (the level and Env as two traces of one tap, 0 at the bottom rule, 1 at the top), Env and Out; knobs
// Gain, Attack, Release; chips Detector, Scale, Lookahead; the Sidechain section.
// Sleep: on a silent input the level is 0, the follower decays to 0 and the region sleeps like the Compressor's.
inline constexpr double kEnvelopeFollowerDbRange = 60.0;
BlockSet envelopeFollowerBlocks(IdSource& ids, const StockModuleOptions& o = {});

// ---- TD.1: the Transient Detector (docs/plans/TD.md "TD.1"; pq/dsp/transient.h) ---------------------------------------
// A group of atom and value blocks around the `transient` atom (LHI Audio ST4b's detector): stereo in, NO audio out (EF
// precedent). Its pieces:
//   detector  det = the Envelope Follower's sidechain section (sidechainSection without Listen: In, or lerp(In, SC, Mix)
//             with Sidechain on); its two channels (`channel` 0 / 1) each through a `lead` of Lookahead, into
//             transient(L, R, Threshold, Retrigger, Focus)
//   outputs   Out (the group's main output) = Bang, the atom's `bang`: a Bool, true for exactly one sample when the
//             transient Amount reaches Threshold (re-armed below max(Threshold − 0.1, Threshold / 2) once Retrigger has
//             passed). Amount = the atom's `out`, 0 … 1 (wire_depth: a unipolar source), on the panel's Amount
//             modsource (drag onto a knob: a Depth cable) and its Amount jack (a plain cable from the atom's output).
//   controls  Threshold 0 … 1 (default kTransientThreshold 0.5, tuned on the fixtures), Retrigger 5 … 500 ms (30 ms),
//             Focus 250 Hz … 4 kHz (1 kHz: the prefilter's centre; coefficients per block), Lookahead 0 / 1 / 2 / 5 /
//             10 ms (BR17.G: 0 ms by default — no latency unless chosen; a stepped curve feeding the leads' const `time`: a
//             change recompiles)
//   lookahead the `lead`s REPORT Lookahead as latency on both outputs (they follow the leads), so the cables that meet
//             them at a top-level block are aligned (lower.h "Aligned cables"; the track reports it, PDC): the bang fires
//             at, or up to Lookahead before, the transient's first sample in the aligned audio (its detection delay is
//             ≤ 54 samples on the drum fixture at the default Threshold).
// Bang into an Envelope's gate in Mode Trigger (pq/meta/envelope.h) starts a one-shot per transient.
// Panel (TD.2): a scrolling trace scope (2 s; views trace_element.cpp "scroll") of the input level max(|L|, |R|) after
// the leads (grey; three element-wise atoms for the scope), Amount (accent) and the bangs as ticks, with the Threshold as
// the scope's level line (its Control binding after the signals: dragged on the scope); knobs Threshold, Retrigger,
// Focus; Amount (modsource + jack) and Bang (Out's jack); Lookahead chips; the Sidechain section. Sleep: the atom's state decays under silence and is flushed
// (Amount exactly 0, no bang); with nothing reading the outputs nothing is scheduled.
BlockSet transientDetectorBlocks(IdSource& ids, const StockModuleOptions& o = {});

}  // namespace pq::doc
