#pragma once

// The scheduler (T1.5, SPEC §7.4 steps 4–5): an optimised TypedPatch (optimise.h) → a flat, backend-neutral
// Schedule that the interpreter (T1.7) turns into an op list and the JIT (T1b) into LLVM IR. Not RT-safe: compiler
// thread. Nothing here runs on the audio thread; the Schedule only describes what the audio thread will run.
//
// ---- What schedule() does ------------------------------------------------------------------------------------
// 1. Dependency graph: one edge per wire, plus an implicit edge from every equation of a solve block to every one of
//    its unknowns (the solution depends on the equations). Edges into DELAYED inputs (PortSpec::delayed: z1.x,
//    delay*.x, phasor.hz, sine_hz.hz, sample_read rate) are marked.
// 2. Tarjan SCCs. A strongly connected component with more than one node (or a self-loop) is feedback. Inside it:
//    - edges into z1.x / delay*.x can be CUT: the node becomes a split pair (z1:read … z1:write, delay*:read …
//      delay:write, pq/dsp/atoms.h); the read runs where the node would, the write at the end of the iteration.
//      WHICH are cut (FD.1): every cycle needs a cut, and the loop's sub-block is the smallest guaranteed tap age
//      among its cut delay lines, so with T the largest age such that cutting every delay line of age ≥ T leaves the
//      SCC acyclic, exactly those are cut. Delay lines shorter than T and the z1s are not split: they run as ordinary
//      fused kernels inside the loop, in dependency order (an FDN whose main taps are tens of milliseconds and whose
//      diffuser stages are a few samples runs in sub-blocks of its shortest MAIN tap; T1b.3: an FIR of z1 taps
//      inside a comb's feedback keeps the comb's sub-blocks). When the delay lines alone cannot break every cycle
//      (a z1 on a cycle of its own), or the SCC holds a solve block, everything is cut and the loop runs per sample;
//    - what is left without the solve edges must be acyclic. Otherwise the cycle has no delay: an error (text,
//      located at a node of the cycle) or, with ScheduleOptions::visualMode, a z1 is inserted on one of its wires
//      and a warning is recorded (Schedule::warnings, insertedDelays). A cycle whose only delay is a delayed input
//      without a split kernel (phasor.hz, sine_hz.hz, sample_read rate) is reported the same way (QUESTIONS
//      Q43);
//    - each solve block's BODY (the nodes on a path from its unknowns to its equations) must not hold stateful
//      fused atoms (they would advance once per Newton iteration) and must not depend on another block that depends
//      on it within the same sample.
// 3. Stages (voice vs global). Global nodes run once per block (lanes = 1); voice nodes run once per voice group
//    (lanes = 8, SPEC §7.4 step 5). Stages alternate global (even index) / voice (odd index); a node goes into the
//    earliest stage of its poly after everything it reads. A voice reducer (voice_sum …) runs inside the voice stage
//    of its input, accumulating over the groups, and its global result is available from the next stage on. A
//    global audio-rate value read by voice ops is broadcast once per block into an 8-lane buffer at the end of the
//    preceding global stage. A feedback loop may not cross the voice/global boundary (error). (TX.cross-track: a loop
//    between tracks is an ordinary global loop here — the partition merged its tracks into one unit, so its SCC is one
//    per-sample Loop region of one global stage. TX.voice-loop will lift this error by fusing an SCC that spans voice
//    and global stages into one per-sample region that runs each active voice group's part, the reduction and the
//    global part per sample; the lowering refuses such wires until then: doc::WireRefusal::VoiceLoop.)
// 4. Regions inside a stage, in this order:
//      Control  — every param/const-rate op of the stage, once per block (frames = 1, lanes = 8: inputs and outputs
//                 are 8-float patterns, kernel.h), then
//      Block    — acyclic audio ops, block-wise, and
//      Loop     — feedback SCCs and audio-rate solve blocks: for (t = 0; t < frames; t += subBlock) run the region's
//                 ops on frames t … t + subBlock − 1. subBlock = 1 (per sample) with a cut z1 or a solve; else the
//                 smallest guaranteed age of the taps its cut delay lines read: with D a lower bound of a delay
//                 line's time in samples, linear ⌊D⌋, cubic ⌊D⌋ − 1, allpass ⌊D − 0.5⌋ (each at least 1: no bound is
//                 per sample). A 250 ms echo then runs in sub-blocks of 12000 frames, i.e. block-wise.
//                 FD.1: D is the low end of the time's value range (pq/graph/value_range.h), an interval analysis
//                 of the expression that feeds the time input: literals, `sr`, a param's declared range (with
//                 ScheduleOptions::trustParamRanges: the engine must clamp params to their ranges), add / sub / mul /
//                 div / neg / abs / min / max / clip / muladd / lerp / select, the bounded sources (phasor, sine,
//                 sine_hz, noise, noise_step, tanh, sin), per channel through pack / channel (a pack of N times is N
//                 bounds, the loop takes the smallest). Evaluated in float32 with the runtime's operations, never
//                 optimistic (a double bound can round above the runtime value and make the tap read a frame the
//                 sub-block has not written yet). What has no compile-time range has no compile-time bound: an
//                 engine source (transport.bpm), a `curve` (its range is run-time data), a range that reaches 0 —
//                 so a time knob that goes down to 0 s (the Delay Tap's) cannot sub-block its loop on this analysis,
//                 whatever its current value. FD.1b: such a loop's sub-block is found while it runs instead
//                 ("Run-time bounds" below).
//    Order. Within a stage and class, ready SCCs are taken depth-first (most recently readied first), so a value is
//    read soon after it is written and few buffers are live; consecutive loops with the same subBlock share one
//    region. OP.5: between a ready item that generated code runs inline, frame by frame (dsp::inlineForm: a
//    per-sample loop, an element-wise atom, a simple stateful atom of a voice stage, a global gain with pattern
//    target and time) and a ready kernel call, the order stays with the form of the item taken last, and a stage
//    starts with its ready calls. A stage's inline items then come in as few groups as its dependencies allow:
//    independent per-sample recursions (a voice's envelopes) next to each other with what leads into them and what
//    reads them, the calls that only read them (a tap, a table read) behind. Generated code runs such a group as
//    one loop over frames, where the recursions overlap in the out-of-order window instead of each loop waiting on
//    its own recurrence (pq/jit/codegen.h, chains). Only the order of independent items changes: every op computes
//    what it computed, on both backends. The rule is a property of the graph and of the atoms, not of a device.
//    FD.6, FREE-RUNNING items: a Block / Loop item of a global stage that reads no signal source (a root input, an
//    engine audio input, a voice reducer — what a sleep segment assumes silent), directly or through any of its
//    inputs: an LFO's phasor and what is computed from it, a noise source. A stateful one never sleeps (its state
//    moves in silence), and a region that does not sleep takes along everything in it — and then whatever reads
//    that region's delay lines (a reverb's loop behind an input path that shared a region with its modulation LFO).
//    So in a stage that has a stateful free-running item AND items that read a signal, the free-running items are
//    taken first (after the Control items: all their drivers are free-running, Control or of an earlier stage) and
//    get regions of their own; the rest of the stage can then sleep ("Sleep plan" below). A stage without that mix
//    is ordered as before. Again only the order of independent items changes.
//    Solve blocks of param/const rate are solved once per block inside the Control region.
// 5. Buffers. Every op output is a virtual value; values get physical buffers by interval reuse (linear scan in op
//    order, LIFO free lists per class: 8-float pattern, block × 1 lane, block × 8 lanes). Element-wise ops
//    (dsp::KernelInfo::inPlaceOk) write over an input whose last read is by that op. A read that happens AFTER an
//    op rather than by it keeps the value alive past that op (it is never taken in place there): the solver's reads
//    of every equation lhs/rhs and every unknown after each body evaluation, the engine's read of a voice output or
//    export at the end of its stage (per group), a reducer accumulator over its whole stage, and a value read inside
//    a loop (Loop region, solve body, or the per-group loop of a voice stage) but defined before it, which lives to
//    after the loop's last op (the next iteration reads it again). A voice value read in a later voice stage gets a
//    per-group buffer (Buffer::perGroup). TX.vca-knob2: in a MEMO CANDIDATE (a global Control region without solves
//    whose ops are memoOps reading params, constants, the tempo (memoExternal) and the region's own values) each op
//    has a param mask (Schedule::memoMask); a value read by an op with another mask, outside the region, or as an
//    output / probe gets a buffer of its own for the whole program (never shared, never written in place), so a backend
//    may skip the ops whose params did not change (while no curve and no tempo did: then all run) and still read every value it keeps. tests/graph/sched_replay.h replays a schedule to prove no buffer is
//    overwritten while live.
// 6. State layout (StateLayout): one entry per (state key, channel) of every stateful kernel node (and per
//    unknown without an initial guess: its previous solution). Keys are TypedPatch::stateKey (call-path hashes, stable
//    across recompiles), tags are (kernel, lanes, size-affecting init: the delay ring's frames). Given the previous
//    layout (ScheduleOptions::previous), every entry whose (key, channel, arena, tag, size) is unchanged keeps its
//    offset; new entries fill holes first-fit, then append. So T1.9's state transfer is a copy of identical ranges
//    (coalesced into a few memcpys), and an unchanged node's state never moves. When the holes make an arena more
//    than twice its live size (+ 4 KiB), it is laid out afresh (StateLayout::compacted; transfer by key still works).
// LIVE CHANNELS (FD.5): a kernel node is emitted as one op per channel, and op (n, ch) reads channel ch of each input
//    (the one channel of a mono input); pack / channel are aliases. So the channels of a wide signal are independent
//    through element-wise code, and a channel of a node that nothing reads — no `out`, `export`, send, tap, probe,
//    reducer or solve block, directly or through other ops, feedback loops included — gets NO op and NO state entry
//    (the lowering's lane mask, lower.h "Lane mask": the lanes a module does not process are not computed inside it).
//    The channels that stay keep their index, so their state keeps its (key, channel) and transfers as before. A node
//    with no channel read at all is emitted whole (optimise() removes those; unoptimised patches schedule as before).
//    Cost: one worklist pass over (node, channel) pairs, skipped when no op node is wider than one channel.
//
// ---- How a backend runs a Schedule (T1.7 interpreter, T1b JIT) -------------------------------------------------
//   for each stage: if global, run its regions once; if voice, for each active voice group g run its regions with
//   the group's voice state (voice arena base + g · voiceStride), externals and per-group buffers. Before the group
//   loop, every Reduce op's output is initialised (sum: 0, highest: −inf …); each group's run combines into it.
//   Region: Control → each op with frames = 1, lanes = 8; Block → each op with the block's frames; Loop → slices of
//   subBlock frames (Blk operands offset by t · lanes floats, Spl operands not offset; FD.1b, Region::numBounds > 0:
//   of the frames its bounds give, "Run-time bounds" below); split writes come last in a loop's op list. TMM.6: a Block / Loop region with factor n runs everything above on frames · n (an oversample
//   region's ops at n·sr; its rate converters read or write the base-rate side, pq/dsp/oversample.h). A SolveBlock inside a region: per frame (Loop) or once (Control) run Newton `iterations` times
//   on its unknowns: write the guess into each unknown's value, run the body ops, residual_i = lhs_i − rhs_i, solve
//   J·Δ = residual (J by finite differences or forward AD: a backend choice) and update; then run the body once more
//   with the final values (body values read after the solve must match the solution) and, for unknowns without an
//   initial guess, store the solution in their state (the next frame's guess).
//   Operands: Buffer (a buffer of Schedule::buffers; patterns are 8 floats), Param (the param block slot, read as an
//   8-float pattern: 8 copies, bools as masks), Const (constants[i], as an 8-float pattern), External (engine-provided
//   data: root inputs, voice.*, transport.*, track/sidechain inputs, clip players; block buffers for audio rate, 8-float
//   patterns for param rate, per group for voice externals). An op input is Spl (bit set in Op::splMask) when its
//   operand is a pattern; kernel inputs that cannot be Spl get a Fill op (the dsp `const` kernel) in front of them.
//   Outputs/exports: global ones are read after the last stage; voice ones at the end of OutputRef::stage, per group.
//
// ---- Run-time bounds (FD.1b: a loop whose delay times have no compile-time floor) -------------------------------
// The stock Delay Tap's time is 0 … 5 s (and its sync time divides by the tempo), so the analysis above gives its
// loop the sub-block 1 whatever the knob shows. A Loop region with Region::numBounds > 0 runs in sub-blocks that are
// chosen while it runs, from the taps its cut delay lines are about to read.
//   WHICH loops. A feedback SCC of a global stage, without a solve, whose compile-time sub-block is below
//   kSufficientSubBlock (a loop that already runs 32 frames at a time is left exactly as FD.1 scheduled it: no
//   run-time work), and that holds delay lines that can be ASKED: every input of the line but the cut one (its time;
//   delay_fade's fade and mode) is driven from outside the SCC — a param, a value of a Control region, an engine
//   source, an audio-rate signal of an earlier region — and the time's range allows a longer tap than the
//   compile-time age (a literal time is never asked: the answer is known).
//   WHICH cuts. As above (the largest threshold whose cuts break every cycle), with the lines that can be asked keyed
//   above every compile-time age, the further-reaching range first: an FDN of Delay Taps (0 … 5 s) with a diffuser's
//   stage delays (a few samples, literal or on a knob) is cut at the taps; the stage delays run as ordinary kernels
//   inside the sub-block. Compile-time lines that still have to be cut cap the sub-block (Region::subBlock, the
//   smallest of their ages; 2^20 when there is none); when a z1 would have to be cut, or the cap is no better than
//   the compile-time schedule, the compile-time schedule stays. This is a choice made once, at compile time: with its
//   taps turned down to a few samples such a loop runs in shorter sub-blocks than cutting the fixed short lines would
//   have given (per sample at worst, as before FD.1b).
//   THE BOUND (Schedule::loopBounds: the region's split READ ops of those lines). dsp::findDelayAge(kernel), called
//   with the read op's own arguments for the frames LEFT in the block (inputs at frame t, the Spl mask the kernel will
//   be called with — a ramped time is its ramp's block —, the state), returns a lower bound on the age of the newest
//   tap the kernel reads in any of those frames: from the smallest time value it will be given (one value for a
//   pattern; one min pass over the block for an audio-rate time) and, for delay_fade, from where its gliding and
//   fading heads are (pq/dsp kernels_memory.cpp delayFadeAge: every head stays inside the hull of the heads now and
//   the times to come; Repitch's Hermite gets an allowance for its rounding, and has no bound while an audio-rate
//   time moves it). The region's sub-block is the smallest of these ages and of Region::subBlock.
//   WHY IT CANNOT BE OPTIMISTIC. A tap can only move through the read op's inputs, and those are complete for the
//   whole block before the region starts: schedule() only asks lines whose inputs come from outside the SCC, gives the
//   loop a region of its own, and checks on the final buffers that no op of the region writes one of them (a region
//   that fails the check runs per sample). So the bound is taken from the very values the kernel will read, not from
//   a prediction of them: a param that changes arrives as the next block's value (or as this block's ramp buffer,
//   which is read); a time that the loop itself computes is never asked. And a bound taken at frame t holds for every
//   later frame of the block — the heads only move between positions the bound already covers — so asking again is
//   an optimisation (the sub-block grows back once a crossfade from a short tap has ended), never a necessity.
//   HOW A BACKEND RUNS IT (both; the output is the per-sample schedule's, bit for bit, whatever the sub-blocks):
//     t = 0; while t < frames: sub = min(Region::subBlock, each bound's age + bias, at least 1); run the frames
//     [t, t + max(sub, kLoopBoundRequery, frames / 16)) (to the block's end at most) in sub-blocks of `sub`; ask again.
//   So a loop that has to run per sample asks at most 16 times a block beyond once per 64 frames, and one that can
//   run block-wise asks once. The interpreter runs every sub-block with its records (1 frame or 1000); generated
//   code has both forms of the region and picks per stretch (pq/jit/codegen.h). LoopBound::bias is 0; tests set 1 to
//   prove that one frame more reads an unwritten frame.
// ScheduleOptions::runtimeLoopBounds = false, or maxLoopSubBlock = 1, schedules none.
//
// ---- Param ramps (TX.smooth: every param is smooth when it changes, in every device, by one mechanism) ---------
// A param-rate value (a param, a value a Control region computes from params, a param-rate engine signal such as
// voice.velocity) changes in steps: at most once per block, by whatever a knob drag, an automation step or a macro
// moved. Read by an audio-rate op, each step is a discontinuity (a click). So every such read is smoothed, at the one
// place every device's params pass through: the boundary between a stage's Control region and its audio regions.
//   - Which reads: an input j of a Kernel op in a Block / Loop region (not in a solve body) whose operand is a real
//     pattern (Param, a pattern Buffer, a param-rate External; never a Const), where dsp::rampableInputs(kernel)
//     allows it (real inputs that can be audio rate, except choices and counts: mux / demux index, counter n, …;
//     state-init and required-Spl inputs) and the kernel exists for Blk there. Nothing is declared per device: a new
//     device, meta module or user patch is smooth by default. A smoothed gain's target is ramped like any input (its
//     audio-rate path keeps the residual of its own one-pole, which now only shapes a new instance's fade-in).
//   - Each distinct (stage, oversample factor, source) gets one param_ramp op (dsp::Atom::ParamRamp: in a Block
//     region of its own, right after the stage's Control region; 8 lanes in voice stages, per voice group, so a voice
//     lane reset at note-on starts it at its value) with its state entry and a Block buffer, Schedule::ramps.
//     Schedule::rampOf maps each such op input to its ramp. The ops themselves keep their Spl operands and masks.
//   - Zero at rest by construction (TX.smooth-fix1): the ramps' states are in a side table (StateEntry::side), their
//     output buffers come after every other buffer (allocated in a second pass), so state arenas and buffers are
//     exactly the ramp-free schedule's. Each stage runs one of two codes per block (and voice group): its ramp-free
//     code — the schedule without the param_ramp regions, every ramped input its pattern — or its RAMP MODE. The
//     image host chooses, outside the stage code (ImageHost::decideRamps / run): ramp mode in a block in which a param
//     or global param-rate external its static ramps follow (RampStage::firstParam / firstExt) changed, for the
//     RampStage::frames after it, in the image's first block, and for a voice group in which a lane started a note
//     (VoiceGroupIO::startMask: its reset
//     lanes take their new values). Static ramps cannot move otherwise, so the ramp-free code is exact. A stage with
//     ramps of other sources (RampStage::checked) also checks those after its Control region and enters ramp mode
//     itself when one moves.
//   - In ramp mode (both backends, the same values): the param_ramp ops run; a ramp that is moving writes its buffer
//     (`active`); an op with a moving ramp among its inputs runs as if every ramped input were Blk (the kernel for
//     splMask without those bits, the ramp buffers as the operands; a not-moving ramp's buffer is filled with its
//     value, dsp::paramRampHold), otherwise as scheduled. (JF.2: generated inline code reads a resting ramp's
//     pattern instead of a held block — the same value; ARCHITECTURE "Param ramps" run time.)
//     A kernel for which dsp::rampsApart holds (any mix of its inputs varies) reads as blocks only the ramps that move.
//   - The ramp: linear from where it is to the new value, over kParamRampSeconds (20 ms) after a rest, within the call
//     while the value moves on from call to call (kernels_ramp.cpp, VS.47: a steady lane is heard one call late). Its
//     state is global or per voice group like any state (hot swap by key).
// ScheduleOptions::paramRamps = false schedules no ramps (references, A/B measurements).
//
// ---- Uniform branches (TX.uniform-branch: a select whose condition cannot change within a block) ----------------
// A select (Kernel op `select`, cond ? a : b) in a Block region whose condition is a pattern (a param, a constant, a
// param-rate engine source or a value of an earlier Control region; not read through a ramp) has the same condition
// for every frame of the block. Its sides need not both be computed: such a select is a BRANCH (Schedule::branches),
// and every op that only it needs, through one of its value inputs, is GUARDED by that side (Schedule::guardOf):
//   - guard 2·b + 0 is branch b's TRUE side (input 1, a), 2·b + 1 its FALSE side (input 2, b);
//   - an op is guarded only when it is a stateless kernel without a resource in the select's region, and every value
//     it writes is read only by ops of that region whose guard lies inside that side (or by the select through that
//     input); a value read by anything else (another region, an output, a probe, a ramp, a solve) keeps it
//     unconditional. So ops with state (delays, filters, phasors, smoothed gains) and everything they read always run:
//     their state advances exactly as before. Shared ops (read through both sides, or also elsewhere) run under the
//     innermost guard that covers every reader: unconditionally at the top level.
//   - nesting: a branch's select may itself be guarded (Branch::parent); its guards then lie inside that one. Outer
//     branches come first (parent guard < 2·b).
// How a backend runs it (optional: computing every op, as without branches, is exactly the same output): at the start
// of the region (per block, per voice group) each branch's state from its condition's lanes (the sign bits, as the
// select reads them; 8 lanes, 16 for a pair of groups, one for a scalar lane): ALL true, NONE true, or MIXED. Side 0
// runs unless NONE, side 1 unless ALL, and only where its parent guard runs. The branch's select (when it runs) is
// cond ? a : b when MIXED, else its output is the chosen input (computed as select(cond, a, a) / select(cond, b, b):
// bit for bit what the select gives, without reading the side that was skipped). A skipped op writes nothing; no
// value it would have written is read in that block (only skipped ops and the select's other input read them), so no
// stale value of an earlier block can leak, whichever side the next block takes. Buffers are allocated as without
// branches (identical schedules with ScheduleOptions::uniformBranches = false, except for these two tables).

// ---- Voice cones (DQ.1a: a voice group skips what a gate keeps silent) ----------------------------------------------
// In a voice stage, a CONE is the work a block-constant condition keeps exactly silent: given a pattern value c of the
// stage's Control region whose kernel gives a bool (the condition: a drum pad's `voice.key == Pad Key`), the values
// that are exactly ±0 under the hypothesis H_c = "c is false (±0) in every checked lane of the group, and the cone's
// states are quiescent in those lanes" (checked: the occupied lanes when a free lane's state is reset before a note
// starts in it — VoiceTable::freeLanesReset — else all 8). Classified as the sleep plan classifies (the atoms' silence rules,
// dsp::silenceInfo) plus: a select whose condition is ±0 is its false side; a stateless kernel whose inputs are all known
// under H (±0, literals, values computed from them) is evaluated (its own kernel, bit for bit); sample_read_* with a
// silent trigger and an inactive playhead gives silent out / playing / right (its position stays); an input read
// through a param ramp (Schedule::rampOf) is its source only while the ramp rests: ±0 when the source is and H holds
// the ramp at rest on 0 (a Ramp state: rem 0 and target ±0, or not started). The ops a cone
// SKIPS (VoiceCone regions: whole regions of its own, which the scheduler forms by ordering a cone's items together
// and closing a region where the cone changes) are those whose every output is ±0 under H or read only by skipped
// ops: stateless kernels, the stateful ones whose state H keeps (z1 / rise / fall / change halves: every checked
// lane's word ≤ ε, then flushed to 0; sample_read: every checked lane inactive; a voice_tap sink, which then records
// nothing for the group), a voice_sum of a silent value (adding ±0). A value a skipped op makes that something else
// reads (an op that runs, a voice output, a probe) is ±0 under H: its buffer is FILLED with zeros instead (per region,
// where the region would have run). At run time, per voice group and block, after the stage's Control region: the
// host checks each cone of the stage (c's checked lanes ±0, its states quiescent; the condition's one pattern and a
// few state words per lane: ImageHost::decideCones) and sets its flag; the backends skip a flagged cone's regions and
// zero their fills (the interpreter: regionConeAsleep; generated code: one branch per region or chain on the cone's
// flag word in aux, HostLayout::coneOff). A cone is kept only when every op it skips lies in its regions. Stages
// with cones never pair groups. Exact but for the ε flush of decaying states (as the sleep plan's). Keyed racks of any
// kind benefit: a voice that is not a chain's key runs none of the chain's per-voice work once that work has gone
// quiet. ScheduleOptions::voiceCones = false (or sleep = false): none.
// ---- Watched taps (JF.1: a display costs nothing while nobody looks at it) ------------------------------------------
// A display tap (signal_tap / trace_tap: a module's scope, a Math module's trace) is a sink that writes its ring only
// while a reader is registered (TapRing::wanted). What FEEDS it still ran every block: above all the voice reducers
// that bring a per-voice signal to the tap's global stage (a Math module inside an instrument: three voice_sums per
// module, each a pass over the block per voice group), which made an unwatched module's face cost more than its DSP.
// So such ops are WATCHED (Schedule::watches, watchOf): a tap op with a resource is watch w (mask bit w mod 64); an op of a
// Block region that is a voice reducer or a kernel without a resource or side effect is watched by the union of its
// readers' masks when every value it writes is read only by watched ops — not by an output, probe, ramp, solve, a
// later frame (after-use) or an op of a Loop / Control region (a value shown by several faces runs while any of them
// is watched). LF.2: a STATEFUL kernel too (an LFO wired to nothing: its phasor, noise, smoothers feed only its face's
// tap): its state PAUSES while unwatched and resumes where it stopped — what only a display reads costs nothing; a
// display's history restarts from there, nothing heard changes. Everything shared with what is heard always runs. How a backend runs it (optional: running every op is the same output):
// once per block the host takes each watch's TapRing::wanted() into a mask (ImageHost::watchMask); a watched op runs
// only when it shares a bit with that mask — the tap op too, so the tap never writes a block its feeders skipped. A skipped op
// writes nothing, and nothing but skipped ops reads what it would have written. AQ.8: with more than kMaxWatches (64:
// one u64) taps several share a bit: what feeds them runs while any of them is looked at. The knobs' modulation rings are
// such taps too (document/lower.h ModulationTap): each driven knob used to export its ring as a metered bus, which ran for
// every voice in every block.

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "pq/core/result.h"
#include "pq/dsp/atoms.h"
#include "pq/graph/infer.h"
#include "pq/graph/inspect.h"

namespace pq::graph {

inline constexpr uint32_t kMaxWatches = 64;  // JF.1: "Watched taps" above (the bits of a mask; AQ.8: shared by more taps)
// ---- Pass-through outputs (CX.3) -------------------------------------------------------------------------------------
// A kernel with a pass-through predicate (dsp::findPassThrough: tuning_hz while its tuning is unmodulated) copies some
// inputs to its outputs in such a call — for a voice group, frames × 8 floats per output, rows that are cold by then
// (CX.1: 13 – 21 % of 64 default instruments × 16 voices). An op is a PASS OP (Schedule::passOps) when it is such a
// kernel of a voice stage's Block region, every input an output copies (dsp::passThroughInput) is an engine block
// (an External, not a pattern: read-only and valid for the whole block), and each output value is read only by ops
// of the same stage after it — not by an output, probe, ramp, solve, a later frame or a reducer's accumulator. Its
// outputs get buffers of their own, never shared nor taken in place (live to the end). A backend may then, per call,
// ask the predicate and, when it holds, skip the kernel and have the outputs' readers read the inputs instead (the
// JIT: the outputs' addresses through a pointer slot, codegen.h); running the kernel as before is the same output.

struct Operand {
  enum class Kind : uint8_t { None, Buffer, Param, Const, External };
  Kind kind = Kind::None;
  uint32_t index = kNone;  // into Schedule::buffers / params / constants / externals
  friend bool operator==(const Operand&, const Operand&) = default;
};

enum class OpKind : uint8_t {
  Kernel,     // dsp kernel `kernel` (incl. split z1/delay reads/writes and the `const` block fill)
  Broadcast,  // in[0]: a 1-lane block → out[0]: the same value in all 8 lanes of a voice-group block (once per block)
  Reduce,     // voice reducer `atom` (voice_sum …): combines in[0] (voice) of every group into out[0] (global)
  Send,       // engine sink `atom` (send): in[0] → bus `resource`
  // VP.4: a hosted plugin (`plugin` atom), ONE op for the node: in = main L, R, sidechain L, R, then the exposed params'
  // triples (id hi const, id lo const, value); out = its main output's channels; `resource` = the plugin slot
  // (Resources::plugins). Global stages only, never in a Loop region; engine::host::pluginKernel runs it.
  Plugin,
};

struct Op {
  OpKind kind = OpKind::Kernel;
  uint8_t lanes = 1;                    // 1 (global) or 8 (voice group, and every Control-region op)
  dsp::Atom kernel = dsp::Atom::Count_; // Kernel only
  AtomId atom = 0xFFFF;                 // registry atom (Reduce/Send, and Kernel ops of atom nodes); 0xFFFF: none
  uint16_t numIn = 0, numOut = 0;       // operands: operands[firstOperand …] = inputs then outputs
  uint16_t channel = 0;                 // channel of the node this op computes
  uint32_t splMask = 0;                 // bit i: input i is an 8-float pattern (Spl); findKernel's mask
  uint32_t firstOperand = 0;
  uint32_t state = kNone;               // index into StateLayout::entries (shared by a split read/write pair)
  uint32_t resource = kNone;            // Kernel: resource index (dsp::kernelInfo(kernel).resource says which
                                        // table kind); Send: bus index
  NodeIndex node = kNone;               // the node it computes (in Schedule::patch(): see `rewritten`)
  Kind valueKind = Kind::Real;          // Reduce: kind of the reduced value (bool reducers combine lane masks:
                                        // sum/highest/loudest = any, lowest = all)
};

enum class RegionKind : uint8_t { Control, Block, Loop };

struct Region {
  RegionKind kind = RegionKind::Block;
  Poly poly = Poly::Global;
  // TMM.6: the oversample factor its ops run at (Block / Loop): every op runs on frames · factor samples (a Loop's
  // sub-blocks count those), its Blk operands are factor-times-longer buffers (Buffer::factor), except a rate
  // converter's base-rate side. 1 for Control regions and everything outside `oversample(n) { … }`.
  uint16_t factor = 1;
  uint32_t stage = 0;
  uint32_t firstOp = 0, numOps = 0;
  uint32_t subBlock = 0;                 // Loop: frames per iteration (≥ 1); 0 for Control/Block. With run-time
                                         // bounds: the most frames per iteration, whatever the bounds give
  uint32_t firstSolve = 0, numSolves = 0; // into Schedule::solves
  // FD.1b (see "Run-time bounds" above): numBounds > 0 marks a Loop region of a global stage whose frames per
  // iteration are found while it runs, from the tap ages of these read ops (Schedule::loopBounds).
  uint32_t firstBound = 0, numBounds = 0;
};

// FD.1b: one cut delay line of a run-time bounded Loop region.
struct LoopBound {
  uint32_t op = kNone;  // its split read op (a DelayRead* kernel of the region): dsp::findDelayAge(kernel) with the
                        // op's own arguments gives the age
  int32_t bias = 0;     // added to that age. 0 always; tests set 1 to prove the bound is tight (a mutation check)
};

// AQ.25: a hosted plugin's readers are in a later global stage than it (two global stages in a row where no voice stage
// lies between), so that they can sleep when it falls silent: a sleep segment looks at values of earlier stages only.
struct Stage {
  Poly poly = Poly::Global;               // even stage index: Global; odd: Voice
  uint32_t index = 0;                     // stage number (stages without ops are omitted from Schedule::stages)
  uint32_t firstRegion = 0, numRegions = 0;
  uint32_t firstOp = 0, numOps = 0;
};

// One `solve(iterations: n) { … }` block (or one channel set of it), solved inside `region`.
struct SolveBlock {
  SolveIndex solve = kNone;
  uint32_t iterations = 1;
  uint32_t region = 0;
  uint32_t firstOp = 0, numOps = 0;        // the body: evaluated every Newton iteration
  uint32_t firstUnknown = 0, numUnknowns = 0;
  uint32_t firstEquation = 0, numEquations = 0;
};

struct SolveUnknown {
  NodeIndex node = kNone;
  uint16_t channel = 0;
  Operand value;   // a Buffer: the solver writes the guess here (frame t) before each body evaluation
  Operand init;    // initial guess, or None: the previous frame's solution (kept in `state`)
  uint32_t state = kNone;
};

struct SolveEquation {
  NodeIndex node = kNone;
  uint16_t channel = 0;
  Operand lhs, rhs;  // residual = lhs − rhs
};

struct Buffer {
  enum class Class : uint8_t { Pattern, Block };
  Class cls = Class::Block;
  uint8_t lanes = 1;      // Block: 1 or 8 (frames · factor · lanes floats); Pattern: always 8 floats
  bool perGroup = false;  // a voice value read in a later voice stage: one copy per voice group
  uint8_t factor = 1;     // Block: TMM.6, a value of an oversample(n) region holds n samples per frame
};

struct External {
  enum class Source : uint8_t { RootInput, Engine };
  Source source = Source::RootInput;
  uint32_t index = 0;     // RootInput: ordinal of the root `in` (node order, as InferOptions::inputs); Engine: 0
  AtomId atom = 0xFFFF;   // Engine: voice.*, transport.*, track.in, sidechain.in, clipPlayer
  uint16_t channel = 0;
  Rate rate = Rate::Audio;  // Audio: a block buffer; Param/Const: an 8-float pattern
  Poly poly = Poly::Global; // Voice: per voice group (8 lanes)
  NodeIndex node = kNone;
  uint32_t clip = 0;      // Engine clipPlayer (T5.4): its `clip` constant, the clip slot whose audio the engine reads;
                          // trackInput (RT.2): its `slot` constant, the input slot it reads
};

struct ConstValue {
  float value = 0.0f;  // bools: the lane mask (dsp::boolMask)
  Kind kind = Kind::Real;
};

struct ParamSlot {
  NodeIndex node = kNone;
  uint64_t key = 0;          // TypedPatch::stateKey of the param node (stable across recompiles)
  Kind kind = Kind::Real;    // bool params are written as masks
  float defaultValue = 0.0f; // normalised (Constant::value); bools 0/1
  bool hasRange = false;
  float rangeMin = 0.0f, rangeMax = 0.0f;
};

struct OutputRef {
  NodeIndex node = kNone;    // the Output or Export node
  bool isExport = false;
  uint16_t channel = 0;
  Operand value;
  Poly poly = Poly::Global;
  uint32_t stage = 0;        // Voice: the engine reads it at the end of this stage, per group
};

// The hot-swap type tag of a state block (SPEC §7.5): state is transferred only between equal tags.
struct StateTag {
  static constexpr uint16_t kSolveGuess = 0xFFFE;  // `kernel` of an unknown's previous-solution block
  uint16_t kernel = 0;    // dsp::Atom of the fused kernel (split pairs use the fused atom's tag), or kSolveGuess
  uint8_t lanes = 1;
  uint8_t factor = 1;     // TMM.6: the oversample factor it runs at (a phasor's increment scale depends on it)
  uint32_t extra = 0;     // delay lines: StateInit::maxDelayFrames (the ring size); svf: StateInit::svfSections; window
                          // (DY.1): windowFrames << 2 | windowOp; 0 otherwise
  friend bool operator==(const StateTag&, const StateTag&) = default;
};

struct StateEntry {
  uint64_t key = 0;        // TypedPatch::stateKey of the node
  uint16_t channel = 0;
  Poly arena = Poly::Global;  // Global: the program arena; Voice: each voice group's block
  StateTag tag;
  uint32_t offset = 0;     // bytes, a multiple of dsp::kStateAlign
  uint32_t size = 0;       // bytes, a multiple of dsp::kStateAlign
  dsp::StateInit init;     // what dsp::initState needs (seed already mixed with key and channel); zeros for a guess
  NodeIndex node = kNone;
  // TX.smooth-fix1: a param_ramp's state, kept in the ramp side table (global, or one block per voice group, as
  // `arena` says) instead of the arena itself: offsets are into that table. The arenas are then the ramp-free ones.
  bool side = false;
};

struct StateLayout {
  std::vector<StateEntry> entries;  // in op order (the order the program touches them)
  uint32_t globalBytes = 0;         // arena size (multiple of 64)
  uint32_t voiceBytes = 0;          // per voice group (multiple of 64)
  uint32_t sideGlobalBytes = 0;     // TX.smooth-fix1: the ramp side table's global part (multiple of 64)
  uint32_t sideVoiceBytes = 0;      // and its block per voice group (multiple of 64)
  bool compacted = false;           // laid out afresh although a previous layout was given (fragmentation)
  // The entry with this key/channel/arena, or nullptr. O(n) (tests, tools); T1.9 builds its own index.
  const StateEntry* find(uint64_t key, uint16_t channel, Poly arena) const noexcept;
};

// ---- Sleep plan (T1.x-silence, SPEC §7.7) -----------------------------------------------------------------------
// Which regions of the global stages may SLEEP: be skipped for a block while their input is silent and their state
// has decayed, their outputs replaced by zero fills (the "constant-output kernel"), chosen at the block boundary by the
// image host (pq/engine/image_host.h) for both backends. Built by schedule() from the atoms' silence declarations
// (pq/dsp/atoms.h: dsp::silenceInfo, dsp::silenceTail):
//   - values are classified under the hypothesis H = "the segment's SOURCES are silent this block, the params its
//     smoothers follow are unchanged since the previous block, and its state is quiescent": Z (exactly ±0 under H, a
//     greatest fixpoint, so feedback loops through delays qualify), K (computed from params, constants and `curve`s of
//     them only, whose publication wakes every segment of an image that reads one:
//     constant while they are unchanged; a z1 of a K value is K and, settled, equal to its input, so x − z1(x) of a K
//     x is Z: a de-zippered coefficient's change term), or neither;
//   - a Block or Loop region of a global stage is sleepable when it has no solve block, its every stateful op keeps
//     its state under H (a memory atom with a Z input: z1, delay lines, rise/fall/change; a z1 of a K value; a gain /
//     gain_add with a Z signal and K target and time) and its sends carry Z values; stateless ops may compute anything
//     that only sleepable ops of its segment read;
//     (AQ.23: whatever its oversample factor; its converters are memory atoms, and its tails count its own frames);
//   - sleepable regions that exchange values (directly or through stateless ops outside them) form one SEGMENT; every
//     value a segment produces that something outside it reads (later regions, later stages, the image's outputs)
//     must be Z, else the region producing it is not sleepable (repeated until stable);
//   - a segment's SOURCES are the values assumed silent that what must hold rests on — the input each kept state needs,
//     its sends, its values read outside it — and that exist when its stage starts: root inputs, track.in / sidechain.in,
//     and values of earlier stages (voice reducers; AQ.25: a hosted plugin's outputs, whose readers are in a later stage
//     for that, and whose op is a region of its own, which never sleeps). AQ.8: only those. A product rests on one silent factor, a constant 0
//     or a value that can fall silent before a LIVE one (an earlier global stage's value that is not Z: an LFO); what
//     only computes a coefficient (a filter's cutoff from an LFO) is not waited for: it used to be, and an LFO is never
//     silent, so the filter never slept;
//   - its STATES are the stateful entries the host checks and flushes: memory (z1 / edge: |v| ≤ ε; a delay line: its
//     last silenceTail() written frames ≤ ε; an svf: every section's states ≤ ε), smoothers (residual exactly 0),
//     settled z1s (nothing to check);
//   - its PARAMS are the params whose change wakes it (the K inputs of its smoothers and settled z1s).
//   - DISPLAYS (AQ.8, "Watched taps"): a display never keeps a segment awake unless somebody looks at it. What only feeds
//     displays (watchOf != 0: taps, an envelope that only draws) asks nothing of the segment: neither its state nor what
//     its taps record has to be silent or constant. While one of its watches is looked at the segment must go on
//     recording what moves, so sources, states and params carry a WATCH MASK: 0 — always waited for —, else only while
//     one of those watches is on (what a tap's value rests on; the state of an envelope that only draws; a param an
//     offset on screen is made of), and SleepSegment::liveWatch are the watches of the taps whose value moves although
//     every source is silent (an LFO in this stage): awake while one of them is looked at. The host runs one block under
//     H before a watched segment sleeps, so its taps then hold the values of silence (TapRing::hold). A tap without a
//     watch (in a Loop region) is waited for like a kept state.
//   - FREE PHASES (CP.7): an LFO is never silent, but where it only moves something silent nobody hears it: a phasor
//     whose rate is K and whose reset is Z keeps its state in the sense that the host knows it (SleepStateKind::Phase), and
//     its region sleeps with what it moves. Its values are not Z: read outside the segment (an output, a region that always
//     runs, a probe) they keep it awake, as before.
//   - VOICES, LATER STAGES (CP.7): voice stages run only while a voice does, so a value only they read need not be Z: its
//     segment is awake in every block with a voice (SleepSegment::voices), and an instrument's LFO rests between its notes.
//     Nor need one that only sleepable regions of a later global stage read (the LFO of a Chorus behind an instrument, before
//     the voices): its segment sleeps while theirs do (SleepSegment::readBy).
// Each sleepable region lists the buffers it FILLS while asleep (its Z values read outside its segment; the others are read
// by nothing then).
enum class SleepStateKind : uint8_t {
  Memory,    // z1 / rise / fall / change: lane 0's word ≤ ε (then flushed to 0)
  Delay,     // a global delay line: the last `tail` frames written ≤ ε (then flushed)
  Smoother,  // gain / gain_add: lane 0's residual exactly 0
  Settled,   // a z1 of a K value: equal to its input while the params are unchanged (not checked)
  Decay,     // EQ.1b, an svf (dsp::hasDecayState): every state word of lane 0 ≤ ε (dsp::decayStateSmall; then flushed)
  SampleRead, // DQ.1a voice cones: a sample_read's playhead, inactive in every occupied lane (not flushed)
  Ramp,      // DQ.1a voice cones: a param_ramp (side table) at rest on 0 in every occupied lane (not flushed)
  Converged, // AU.dsp, a follower on a C input (dsp::hasConvergeState): y did not move in a block that ran under H from
             // the segment's other states flushed (dsp::convergeStateStill: a fixed point, kept; or decayed to ≤ ε
             // toward 0, set to 0)
  Phase,     // CP.7, a phasor / sine_hz at a K rate (`op`'s input 0) with a Z reset: nothing to wait for. It moves on
             // while it sleeps, a known step a frame, which the host adds (dsp::phaseIncrement): exactly the phase it
             // would have had
};

struct SleepState {
  uint32_t entry = kNone;  // StateLayout::entries
  SleepStateKind kind = SleepStateKind::Memory;
  uint32_t tail = 0;       // frames of history (dsp::silenceTail)
  uint32_t op = kNone;     // CP.7, Phase: Schedule::ops index of the phasor (whose input 0 the host reads its rate from)
  uint64_t watch = 0;      // AQ.8 ("Displays"): 0, or checked only while one of these watches is looked at
};

struct SleepSegment {
  uint32_t stage = 0;                       // Schedule::stages index (a global stage)
  uint32_t firstSource = 0, numSources = 0;  // into SleepPlan::sources
  uint32_t firstState = 0, numStates = 0;    // into SleepPlan::states
  uint32_t firstParam = 0, numParams = 0;    // into SleepPlan::params (param slot indices)
  uint32_t tailFrames = 0;                   // its longest memory (informational: the tail after the last sound)
  bool feedback = false;                     // holds a Loop region (its tail decays rather than ends exactly)
  bool voices = false;                       // CP.7: voice stages read values of it that are not Z: awake while a voice runs
  uint32_t readBy = 0;                       // CP.7: bit k mod 32: segment k, of this stage or a later one, reads such
                                             // values: awake unless every one of those sleeps through the block
  uint64_t liveWatch = 0;                    // AQ.8 ("Displays"): the watches whose displays move while it is silent
};

struct RegionSleep {
  uint32_t segment = kNone;                 // the region's segment, or kNone: always runs
  uint32_t firstFill = 0, numFills = 0;     // into SleepPlan::fills (Schedule::buffers indices)
};

struct SleepPlan {
  std::vector<SleepSegment> segments;
  std::vector<Operand> sources;             // External or Buffer operands, read at the start of the segment's stage
  std::vector<uint64_t> sourceWatch;        // AQ.8 ("Displays"): parallel to sources: 0, or the watches it matters to
  std::vector<SleepState> states;
  std::vector<uint32_t> params;
  std::vector<uint64_t> paramWatch;         // parallel to params: as sourceWatch
  std::vector<uint32_t> fills;
  std::vector<RegionSleep> regions;         // parallel to Schedule::regions (empty: nothing sleeps)
  // Nothing in a global stage keeps state outside the segments (and no send runs outside them): with every segment
  // asleep, silent outputs and no voices, running the image changes nothing (ProcessContext::dormant).
  bool dormantCapable = false;
  // The longest delay-line memory of the voice stages (dsp::silenceTail; z1s not counted): how long a released voice
  // may still sound after its outputs fall silent (the VoiceEngine's voice end, pq/engine/voices.h).
  uint32_t voiceTailFrames = 0;
};

// DQ.1a: the voice cones (see "Voice cones" above).
struct VoiceCone {
  uint32_t stage = 0;                       // Schedule::stages index (a voice stage)
  Operand cond;                             // the condition's pattern (a Buffer of the stage's Control region)
  uint32_t firstState = 0, numStates = 0;   // into VoiceConePlan::states (kind Memory or SampleRead)
};
struct VoiceConeRegion {
  uint32_t cone = kNone;                    // the cone it belongs to, or kNone: always runs
  uint32_t firstFill = 0, numFills = 0;     // into VoiceConePlan::fills (Schedule::buffers indices, never perGroup)
};
struct VoiceConePlan {
  std::vector<VoiceCone> cones;
  std::vector<SleepState> states;
  std::vector<uint32_t> fills;
  std::vector<VoiceConeRegion> regions;     // parallel to Schedule::regions (empty: no cone)
  bool any() const noexcept { return !cones.empty(); }
};

// A live probe (T4.5, pq/graph/inspect.h): a value the host copies into the probe's tap. Its value is kept alive past
// its last read (and stored by generated code) until the host reads it: after the last stage for a global value, after
// each voice group of `stage` for a voice value. Nothing else of the schedule depends on probes: the same patch
// schedules to the same ops, regions, sleep plan and state layout with or without them (only buffer indices differ).
struct ProbeRef {
  uint32_t id = 0;          // ProbePoint::id
  Operand value;            // Buffer, External, Param or Const
  Poly poly = Poly::Global;
  Kind kind = Kind::Real;   // Bool: lane masks
  uint32_t stage = kNone;   // voice: Schedule::stages POSITION (not Stage::index) of the stage it is read at; global: kNone
  uint32_t region = kNone;  // Schedule::regions index of the op that writes it (kNone: param, const, engine source):
                            // a global value of a sleeping region reads 0
  bool voiceSum = false;    // ProbePoint::voiceSum
};

// A z1 inserted by visualMode into a delay-free cycle.
struct InsertedDelay {
  NodeIndex z1 = kNone;        // the new node (in *Schedule::rewritten)
  NodeIndex consumer = kNone;  // whose input it now feeds
  uint16_t input = 0;
};

// TX.smooth (see "Param ramps" above): one param_ramp op and the value it smooths.
struct Ramp {
  uint32_t op = kNone;   // its param_ramp op (Schedule::ops)
  Operand source;        // the pattern it follows (Param, pattern Buffer or param-rate External)
  Operand out;           // its Block buffer (lanes and factor of the ops reading it)
  // Its source can change only when a param does or a voice lane starts a note: params, constants, note-on-static
  // voice signals (velocity, note Hz / degree, index, unison count), global param-rate engine sources and root inputs
  // (one value per block: transport.bpm) through stateless Control ops. Such a ramp moves only in blocks the host
  // foresees (RampStage); the others are checked by the stage code itself.
  bool staticSource = false;
};

// TX.smooth-fix1: what the image host needs to choose, per stage and block, between the stage's ramp-free code and
// its ramp mode (see "Param ramps" above).
struct RampStage {
  bool ramps = false;      // the stage has param ramps
  bool checked = false;    // some of them have a source that is not static (the stage code checks those per block)
  uint32_t firstParam = 0, numParams = 0;  // into Schedule::rampParams: the params its static ramps follow
  uint32_t firstExt = 0, numExts = 0;      // into Schedule::rampExternals: the global param-rate externals they follow
  uint32_t frames = 0;     // a ramp's length in frames of the block (at the base rate)
};

// TX.uniform-branch (see "Uniform branches" above): one select whose condition is uniform over the block.
struct Branch {
  uint32_t op = kNone;      // the select (Schedule::ops): input 0 the condition (a pattern), 1 the true side, 2 the false
  uint32_t region = kNone;  // its region (a Block region; its guarded ops are all in it)
  uint32_t parent = kNone;  // the guard the select itself runs under (2·branch + side, a lower branch), or kNone
};

struct Schedule {
  std::vector<Stage> stages;
  std::vector<Region> regions;
  std::vector<Op> ops;
  std::vector<Operand> operands;
  std::vector<SolveBlock> solves;
  std::vector<SolveUnknown> unknowns;
  std::vector<SolveEquation> equations;
  std::vector<Buffer> buffers;
  std::vector<External> externals;
  std::vector<ConstValue> constants;
  std::vector<ParamSlot> params;
  std::vector<OutputRef> outputs;
  StateLayout state;
  double sampleRate = 0.0;
  std::vector<Diagnostic> warnings;          // visualMode: one per inserted z1; a level-sensitive reset fed by
                                             // voice.gate (Q14)
  std::vector<InsertedDelay> insertedDelays;
  // Set when visualMode inserted z1s: the patch every NodeIndex above refers to (the input patch plus the z1s,
  // whose indices follow the input's). Null otherwise: NodeIndex values refer to the input patch.
  std::shared_ptr<const TypedPatch> rewritten;
  SleepPlan sleep;                           // T1.x-silence (see "Sleep plan" above)
  std::vector<ProbeRef> probes;              // T4.5: ScheduleOptions::probes that have a value (in request order)
  std::vector<Ramp> ramps;                   // TX.smooth (see "Param ramps" above)
  // Parallel to `operands` (empty when there are no ramps): for an op input that reads a ramp while it moves, the
  // index into `ramps`; kNone otherwise.
  std::vector<uint32_t> rampOf;
  // TX.smooth-fix1: per Schedule::stages position (empty when there are no ramps), and the param lists they index.
  std::vector<RampStage> rampStages;
  std::vector<uint32_t> rampParams;
  std::vector<uint32_t> rampExternals;
  // TX.vca-knob2 (see "5. Buffers"): per op (empty when no region is a memo candidate), for the ops of memo candidates,
  // the params the op depends on through the region (bit p mod 64 for param p; 0: constants only); 0 elsewhere. A
  // backend may run such an op only in a block in which a param of its mask, any curve the image reads or a memoExternal
  // changed (and in the first block; engine::host::ImageHost::paramsChangedMask has every bit set in those): every
  // value read across a mask boundary has a buffer of its own.
  std::vector<uint64_t> memoMask;
  // TX.uniform-branch (see "Uniform branches" above): the branches (outer first) and, per op (empty when there are
  // none), its guard: kNone (unconditional) or 2·b + side of branch b.
  std::vector<Branch> branches;
  std::vector<uint32_t> guardOf;
  // JF.1 (see "Watched taps" above): the display taps whose feeding ops run only while the tap is watched — per watch
  // the tap op (a signal_tap / trace_tap with a resource) — and per op (empty when there are none) its watch mask: 0
  // (always runs), or bit w mod kMaxWatches for each watch w what it computes ends in.
  std::vector<uint32_t> watches;
  std::vector<uint64_t> watchOf;
  // CX.3 (see "Pass-through outputs" above): the ops whose outputs a backend may hand on as the inputs they copy.
  std::vector<uint32_t> passOps;
  std::vector<LoopBound> loopBounds;         // FD.1b (see "Run-time bounds" above): per region, Region::firstBound
  VoiceConePlan cones;                       // DQ.1a (see "Voice cones" above)

  std::span<const Operand> inputs(const Op& op) const noexcept { return {operands.data() + op.firstOperand, op.numIn}; }
  std::span<const Operand> outputsOf(const Op& op) const noexcept {
    return {operands.data() + op.firstOperand + op.numIn, op.numOut};
  }
  uint32_t blockBuffers() const noexcept;    // buffers of class Block (the scratch-buffer count)
  uint32_t patternBuffers() const noexcept;
};

// What a memo candidate may hold: a kernel whose outputs are the same while its inputs are (no state, no resource) — or a
// `curve`: its slot tells when it changes (dsp::CurveSlot::version; the image host then has everything run).
bool memoOp(const Op& op) noexcept;
// An engine value that rarely moves and is one value per block: transport.bpm, transport.playing at param rate. A memo
// candidate may read it; the image host compares it with the previous block's (ImageHost::takeMemoExts).
bool memoExternal(const External& x) noexcept;

// Builds `s.sleep` for a complete schedule (schedule() calls it; ScheduleOptions::sleep = false keeps only the voice
// tail).
void planSleep(Schedule& s);
// DQ.1a ("Voice cones" above): the cones of a complete schedule. draftVoiceCones gives, per node of the scheduled
// patch, the cone its ops would be skipped by (0: none, k: cone k − 1), for a second schedule() that orders each cone's
// items together; planVoiceCones builds s.cones on that schedule from the same conditions, keeping only the regions
// all of whose ops a cone skips. A condition names its op across the two schedules: its node and kernel (channel 0, a
// bool output, in a voice stage's Control region; BR.AG: the node alone could name another op of a node that lowers
// to several); one that names no op, or several, plans no cone.
struct VoiceConeCondition {
  NodeIndex node = kNone;
  dsp::Atom kernel = dsp::Atom::Count_;
};
std::vector<uint32_t> draftVoiceCones(const Schedule& s, std::vector<VoiceConeCondition>* conditions);
void planVoiceCones(Schedule& s, std::span<const VoiceConeCondition> conditions);

struct ScheduleOptions {
  double sampleRate = 48000.0;          // > 0: sizes delay rings, values `sr`, converts delay `max`
  bool visualMode = false;              // delay-free cycle: insert z1 + warning instead of an error
  bool trustParamRanges = true;         // param ranges bound delay times (loop sub-blocks; pq/graph/value_range.h)
  // FD.1: > 0 caps every loop's sub-block and every delay line's tap age. 1: every loop runs per sample, cut as if no
  // delay time had a bound (references and A/B measurements of the sub-blocked schedule).
  uint32_t maxLoopSubBlock = 0;
  // FD.1b: a loop whose compile-time sub-block is below kSufficientSubBlock may be cut at delay lines whose tap age is
  // asked for while it runs (Region::numBounds). false: compile-time bounds only (FD.1's schedule, op for op).
  bool runtimeLoopBounds = true;
  const StateLayout* previous = nullptr;  // keep the offsets of unchanged state (hot swap, T1.9)
  // false: every value gets its own buffer and nothing runs in place (buffer index = value identity). Everything
  // else is identical to the shared schedule, op for op. For checkers (tests/graph/sched_replay.h) and debugging.
  bool shareBuffers = true;
  // T1.x-silence: build Schedule::sleep (false: nothing sleeps; the voice tail is computed either way).
  bool sleep = true;
  SourceText source{};                  // optional: errors as file:line:col (root-patch node spans)
  // T4.5: values to keep readable for live probes (Schedule::probes). A point without a value (node kNone, a sink, an
  // output that is never computed) is left out, not an error.
  std::span<const ProbePoint> probes;
  // TX.smooth: smooth param-rate values at audio-rate inputs (Schedule::ramps). false: none (the T1.5 schedule).
  bool paramRamps = true;
  // TX.uniform-branch: find selects of block-uniform conditions and guard what only one side needs
  // (Schedule::branches). false: none (the schedule before TX.uniform-branch, op for op and buffer for buffer).
  bool uniformBranches = true;
  // DQ.1a: voice cones (see "Voice cones" above; only with `sleep`). false: none (the schedule op for op as before).
  bool voiceCones = true;
};

// FD.1b: a loop with a compile-time sub-block of at least this many frames keeps it (no run-time work at all).
inline constexpr uint32_t kSufficientSubBlock = 32;
// FD.1b, how a backend runs a run-time bounded loop (both backends use these; "Run-time bounds" above): it asks for
// the bound again after max(bound, kLoopBoundRequery, frames / 16) frames, so at most 16 times per block and delay
// line beyond one per kLoopBoundRequery frames.
inline constexpr uint32_t kLoopBoundRequery = 64;

struct ScheduleResult {
  Schedule schedule;                    // complete only when diagnostics is empty
  std::vector<Diagnostic> diagnostics;  // errors
  // BR.A: per feedback loop refused because it crosses the voice/global boundary or an oversample region's (the
  // errors below), the loop's nodes (one strongly connected component): what the caller maps back to the wires that
  // close it (engine::UnitLoopFailure, the playback link's cut wires).
  std::vector<std::vector<NodeIndex>> refusedLoops;
  bool ok() const noexcept { return diagnostics.empty(); }
};

// Errors: delay-free cycles (text mode), feedback whose only delay has no split kernel (text mode), feedback across
// the voice/global boundary, solve blocks that are malformed for scheduling (an unknown no equation reads, an
// equation that reads no unknown, a stateful atom in a body, an initial guess that depends on its own block, blocks
// that depend on each other), non-constant state-init inputs (delay `max`, z1 `init`, noise `seed`, tables), event
// rate, and a TypedPatch whose durations are still in seconds (run optimise() first).
ScheduleResult scheduleDetailed(const TypedPatch& patch, const ScheduleOptions& options = {});
// The schedule, or an Error holding every diagnostic (formatted with the source line when options.source is set).
Result<Schedule> schedule(const TypedPatch& patch, const ScheduleOptions& options = {});

// Text form of a schedule for `pqc dump-schedule` (T1.10) and tests: stages, regions, ops with operands, solve
// blocks, buffers, externals, params, outputs, state layout. `patch` is the TypedPatch passed to schedule() (the
// dump uses Schedule::rewritten instead when it is set). State keys are printed only with `withKeys` (they are
// hashes, so expected dumps in tests leave them out).
std::string dump(const Schedule& s, const TypedPatch& patch, bool withKeys = false);

}  // namespace pq::graph
